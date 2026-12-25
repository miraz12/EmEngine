#version 300 es
// =============================================================================
// Shader: pbrLight.frag
// Purpose: Physically-based rendering with Cook-Torrance BRDF, cascaded shadow
// mapping, and image-based lighting
// =============================================================================
precision highp float;
precision highp sampler2DArrayShadow;

#define NR_POINT_LIGHTS 48 // must match gfx::kMaxPointLights
#define NUM_CASCADES 3

// ============================================================
// UNIFORMS
// ============================================================

// G-Buffer inputs (from Geometry Pass)
uniform sampler2D gPositionAo;      // RGB: world position, A: ambient occlusion
uniform sampler2D gNormalMetal;     // RGB: world normal, A: metallic
uniform sampler2D gAlbedoSpecRough; // RGB: albedo, A: roughness
uniform sampler2D gEmissive;        // RGB: emissive color, A: unused

// Shadow mapping
uniform sampler2DArrayShadow depthMapArray; // CSM shadow map array
// Point light shadows: six faces per light (see ShadowPass), compared in
// hardware like the cascades.
uniform sampler2DArrayShadow pointShadowArray;

// Image-Based Lighting (IBL) maps
uniform samplerCube irradianceMap; // Diffuse irradiance cubemap
uniform samplerCube prefilterMap; // Specular pre-filtered environment map (5 mip levels)
uniform sampler2D brdfLUT; // BRDF integration lookup table

// ============================================================
// UNIFORM BUFFER OBJECTS
// ============================================================

// Camera UBO (binding point 1)
layout(std140) uniform CameraData
{
  mat4 viewMatrix;
  mat4 projMatrix;
  mat4 viewProjMatrix;
  vec4 cameraPosition; // xyz = camPos, w = unused
};

// Cascade data UBO (binding point 0)
layout(std140) uniform CascadeData
{
  mat4 lightSpaceMatrices[NUM_CASCADES];
  vec4 cascadeSplits; // xyz = far depth of each cascade
  ivec4 config;       // x: numCascades, y: shadowMapSize
};

// Point light data structure (matches C++ PointLightData, 48 bytes)
struct PointLightData
{
  vec4 positionRadius;   // xyz = position, w = radius
  vec4 colorIntensity;   // xyz = color, w = shadow slot (-1 = none)
  vec4 attenuation;      // x = constant, y = linear, z = quadratic, w = unused
};

// Lighting UBO (binding point 2)
layout(std140) uniform LightingData
{
  vec4 dirLightDirection;              // xyz = direction, w = ambient (IBL) scale
  vec4 dirLightColor;                  // xyz = color, w = intensity
  PointLightData pointLights[NR_POINT_LIGHTS];
  ivec4 lightConfig;                   // x = numPointLights, y = debugView, zw = unused
};

in vec2 texCoords;
out vec4 FragColor;

const float PI = 3.14159265359;
const float EPSILON = 0.0001;

// ============================================================
// SECTION: Cook-Torrance BRDF Components
// ============================================================

// Trowbridge-Reitz GGX normal distribution function
// Describes the distribution of microfacet normals for specular highlights
// Params: normal (surface), H (half-vector), roughness [0=smooth, 1=rough]
// Returns: NDF value controlling specular highlight shape
float
DistributionGGX(vec3 normal, vec3 H, float roughness)
{
  float a = roughness * roughness;
  float a2 = a * a;
  float NdotH = max(dot(normal, H), 0.0);
  float NdotH2 = NdotH * NdotH;

  float nom = a2;
  float denom = (NdotH2 * (a2 - 1.0) + 1.0);
  denom = PI * denom * denom;

  return nom / denom;
}

// Schlick-GGX geometry function for direct lighting
// Models self-shadowing/masking of microfacets
// Uses k=(r+1)²/8 for direct lighting (differs from IBL version)
// Params: NdotV (N·V dot product), roughness
// Returns: Geometry occlusion factor [0-1]
float
GeometrySchlickGGX(float NdotV, float roughness)
{
  float r = (roughness + 1.0);
  float k = (r * r) / 8.0;

  float nom = NdotV;
  float denom = NdotV * (1.0 - k) + k;

  return nom / denom;
}

// Smith's geometry function combining view and light directions
// G = G₁(v) × G₁(l) where G₁ uses Schlick-GGX
// Params: normal, viewDir, L (light direction), roughness
// Returns: Combined geometry occlusion factor
float
GeometrySmith(vec3 normal, vec3 viewDir, vec3 L, float roughness)
{
  float NdotV = max(dot(normal, viewDir), 0.0);
  float NdotL = max(dot(normal, L), 0.0);
  float ggx2 = GeometrySchlickGGX(NdotV, roughness);
  float ggx1 = GeometrySchlickGGX(NdotL, roughness);

  return ggx1 * ggx2;
}

// Fresnel-Schlick approximation
// Describes how light reflects at different angles (Fresnel effect)
// Uses Schlick's approximation: F₀ + (1-F₀)(1-cos θ)⁵
// Params: cosTheta (H·V), specularColor (F₀ reflectance at normal incidence)
// Returns: Fresnel reflectance [0-1 per channel]
vec3
fresnelSchlick(float cosTheta, vec3 specularColor)
{
  return specularColor + (1.0 - specularColor) * pow(1.0 - cosTheta, 5.0);
}

// Fresnel-Schlick with roughness for IBL
// Modified Fresnel that accounts for surface roughness
// Rougher surfaces have less pronounced Fresnel effect
// Params: cosTheta (N·V), F₀, roughness
// Returns: Roughness-modulated Fresnel reflectance
vec3
fresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness)
{
  return F0 + (max(vec3(1.0 - roughness), F0) - F0) *
                pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// ============================================================
// SECTION: Cascaded Shadow Mapping (CSM)
// ============================================================

// Sample shadow from a specific CSM cascade with PCF filtering
// Uses 3×3 PCF (Percentage-Closer Filtering) with hardware shadow comparison
// Params: fragPos (world position), normal, lightDir, cascadeIndex [0-3]
// Returns: Shadow factor [0=fully shadowed, 1=fully lit]
float
SampleCascadeShadow(vec3 fragPos, vec3 normal, vec3 lightDir, int cascadeIndex)
{
  // Transform to light space for selected cascade
  vec4 fragPosLightSpace =
    lightSpaceMatrices[cascadeIndex] * vec4(fragPos, 1.0);
  vec3 projCoords = fragPosLightSpace.xyz / fragPosLightSpace.w;
  projCoords = projCoords * 0.5 + 0.5;

  // Out of bounds check - return 1.0 (fully lit) if outside shadow map coverage
  if (projCoords.x < 0.0 || projCoords.x > 1.0 || projCoords.y < 0.0 ||
      projCoords.y > 1.0 || projCoords.z < 0.0 || projCoords.z > 1.0) {
    return 1.0;
  }

  // Adaptive bias - scale with cascade index to account for precision differences
  float cascadeBiasScale = 1.0 + float(cascadeIndex) * 0.5;
  float bias = max(0.005 * (1.0 - dot(normal, -lightDir)), 0.002) * cascadeBiasScale;
  float currentDepth = projCoords.z - bias;

  // PCF with hardware shadow sampling
  float shadow = 0.0;
  vec2 texelSize = 1.0 / vec2(float(config.y)); // shadowMapSize

  for (int x = -1; x <= 1; ++x) {
    for (int y = -1; y <= 1; ++y) {
      vec2 offset = vec2(x, y) * texelSize;
      // Hardware PCF via shadow2DArray (compare happens in hardware)
      shadow += texture(
        depthMapArray,
        vec4(projCoords.xy + offset, float(cascadeIndex), currentDepth));
    }
  }
  shadow /= 9.0;

  return shadow;
}

// Main shadow calculation with cascade selection and blending
// Selects appropriate cascade based on view-space depth
// Blends between cascades in 10% overlap regions for smooth transitions
// Params: fragPos (world position), normal, lightDir
// Returns: Final shadow factor with cascade blending
float
ShadowCalculation(vec3 fragPos, vec3 normal, vec3 lightDir)
{
  // Calculate view-space depth for cascade selection
  vec4 viewPos = viewMatrix * vec4(fragPos, 1.0);
  float viewDepth = abs(viewPos.z);

  // Past the last cascade nothing is rendered into the shadow map: fully lit.
  float shadowEnd = cascadeSplits.z;
  if (viewDepth >= shadowEnd) {
    return 1.0;
  }

  // Select cascade based on view depth
  int cascadeIndex = 0;
  if (viewDepth > cascadeSplits.y) {
    cascadeIndex = 2;
  } else if (viewDepth > cascadeSplits.x) {
    cascadeIndex = 1;
  }

  // Sample shadow from selected cascade
  float shadow = SampleCascadeShadow(fragPos, normal, lightDir, cascadeIndex);

  if (cascadeIndex < NUM_CASCADES - 1) {
    // Blend into the next cascade over the last 10% of this one. Taking the
    // minimum of the two avoids bright seams.
    float currentSplit = (cascadeIndex == 0) ? 0.0 : cascadeSplits.x;
    float nextSplit = (cascadeIndex == 0) ? cascadeSplits.x : cascadeSplits.y;
    float blendRange = (nextSplit - currentSplit) * 0.1;
    if (viewDepth > nextSplit - blendRange) {
      float shadowNext =
        SampleCascadeShadow(fragPos, normal, lightDir, cascadeIndex + 1);
      shadow = min(shadow, shadowNext);
    }
  } else {
    // Fade the last cascade out instead of ending shadows on a hard line.
    shadow = mix(shadow, 1.0, smoothstep(shadowEnd * 0.85, shadowEnd, viewDepth));
  }

  return shadow;
}

// ============================================================
// SECTION: Point Light Shadows
// ============================================================

// Must match kPointFaceDir / kPointFaceUp in ShadowPass.cpp, and
// LightingUtil::kPointShadowNear / kPointShadowMapSize.
const vec3 kFaceDir[6] = vec3[6](vec3(1.0, 0.0, 0.0), vec3(-1.0, 0.0, 0.0),
                                 vec3(0.0, 1.0, 0.0), vec3(0.0, -1.0, 0.0),
                                 vec3(0.0, 0.0, 1.0), vec3(0.0, 0.0, -1.0));
const vec3 kFaceUp[6] = vec3[6](vec3(0.0, -1.0, 0.0), vec3(0.0, -1.0, 0.0),
                                vec3(0.0, 0.0, 1.0), vec3(0.0, 0.0, -1.0),
                                vec3(0.0, -1.0, 0.0), vec3(0.0, -1.0, 0.0));
const float POINT_SHADOW_NEAR = 0.1;
const float POINT_SHADOW_TEXEL = 1.5 / 256.0; // PCF tap spacing in uv.

// Returns 1 where the light reaches the fragment, 0 where it is blocked.
float
PointShadow(float slot,
            vec3 lightPos,
            float farPlane,
            float range,
            vec3 fragPos,
            vec3 normal)
{
  // Normal offset in proportion to the shadow texel footprint at this range.
  vec3 v = fragPos + normal * (0.02 + 0.012 * range) - lightPos;
  vec3 a = abs(v);
  int face = (a.x >= a.y && a.x >= a.z) ? (v.x > 0.0 ? 0 : 1)
             : (a.y >= a.z)             ? (v.y > 0.0 ? 2 : 3)
                                        : (v.z > 0.0 ? 4 : 5);
  vec3 forward = kFaceDir[face];
  vec3 up = kFaceUp[face];
  vec3 side = cross(forward, up);

  float depthAlong = dot(forward, v);
  vec2 uv = vec2(dot(side, v), dot(up, v)) / depthAlong * 0.5 + 0.5;
  float n = POINT_SHADOW_NEAR;
  float f = farPlane;
  float depth =
    ((f + n) / (f - n) - 2.0 * f * n / ((f - n) * depthAlong)) * 0.5 + 0.5;

  float layer = slot * 6.0 + float(face);
  vec2 texel = vec2(POINT_SHADOW_TEXEL);
  float lit = 0.0;
  lit += texture(pointShadowArray, vec4(uv + vec2(-0.5, -0.5) * texel, layer, depth));
  lit += texture(pointShadowArray, vec4(uv + vec2(0.5, -0.5) * texel, layer, depth));
  lit += texture(pointShadowArray, vec4(uv + vec2(-0.5, 0.5) * texel, layer, depth));
  lit += texture(pointShadowArray, vec4(uv + vec2(0.5, 0.5) * texel, layer, depth));
  return lit * 0.25;
}

// ============================================================
// SECTION: PBR Lighting Calculations
// ============================================================

// Calculate PBR lighting contribution from directional light
// Applies Cook-Torrance BRDF with CSM shadows
// Formula: (kD·albedo/π + specular)·radiance·(N·L)·shadow
// Uses global dirLightDirection/dirLightColor from LightingData UBO
// Params: fragPos, viewDir, normal, roughness, metallic, specularColor, albedo
// Returns: RGB lighting contribution
vec3
CalcDirectionalLightPBR(vec3 fragPos,
                        vec3 viewDir,
                        vec3 normal,
                        float roughness,
                        float metallic,
                        vec3 specularColor,
                        vec3 albedo)
{
  // calculate per-light radiance
  vec3 L = normalize(-dirLightDirection.xyz);
  vec3 H = normalize(viewDir + L);
  vec3 radiance = dirLightColor.xyz * dirLightColor.w; // w = intensity

  // cook-torrance brdf
  float NDF = DistributionGGX(normal, H, roughness);
  float G = GeometrySmith(normal, viewDir, L, roughness);
  vec3 F = fresnelSchlick(max(dot(H, viewDir), 0.0), specularColor);

  vec3 kS = F;
  vec3 kD = vec3(1.0) - kS;
  kD *= 1.0 - metallic;

  vec3 numerator = NDF * G * F;
  float denominator = max(
    4.0 * max(dot(normal, viewDir), 0.0) * max(dot(normal, L), 0.0), 0.0001);
  vec3 specular = numerator / denominator;

  // Calculate shadow with CSM
  float NdotL = max(dot(normal, L), 0.0);
  float shadowFactor = ShadowCalculation(fragPos, normal, dirLightDirection.xyz);

  return (kD * albedo / PI + specular) * radiance * NdotL * shadowFactor;
}

// Calculate PBR lighting contribution from point light
// Applies Cook-Torrance BRDF with inverse-square attenuation
// No shadows for point lights (only directional light has CSM)
// Params: light (PointLightData from UBO), fragPos, viewDir, normal, roughness,
// metallic, specularColor, albedo
// Returns: RGB lighting contribution
vec3
CalcPointLightPBR(PointLightData light,
                  vec3 fragPos,
                  vec3 viewDir,
                  vec3 normal,
                  float roughness,
                  float metallic,
                  vec3 specularColor,
                  vec3 albedo)
{
  vec3 lightPos = light.positionRadius.xyz;
  vec3 L = normalize(lightPos - fragPos);
  float NdotL = max(dot(normal, L), 0.0);
  float distance = length(lightPos - fragPos);
  // Inverse square, windowed so it reaches exactly zero at the radius
  // instead of being cut off there.
  float radius = light.positionRadius.w;
  float ratio = distance / radius;
  float window = clamp(1.0 - ratio * ratio * ratio * ratio, 0.0, 1.0);
  // Facing away or out of reach: skip the BRDF and the shadow lookup.
  if (NdotL <= 0.0 || window <= 0.0) {
    return vec3(0.0);
  }
  float attenuation = window * window / max(distance * distance, 0.01);
  vec3 radiance = light.colorIntensity.xyz * attenuation;
  // Too faint to see: not worth the BRDF or four shadow taps.
  if (max(max(radiance.r, radiance.g), radiance.b) * NdotL < 0.002) {
    return vec3(0.0);
  }
  if (light.colorIntensity.w >= 0.0) {
    radiance *= PointShadow(
      light.colorIntensity.w, lightPos, radius, distance, fragPos, normal);
    if (radiance == vec3(0.0)) {
      return vec3(0.0);
    }
  }

  // cook-torrance brdf
  vec3 H = normalize(viewDir + L);
  float NDF = DistributionGGX(normal, H, roughness);
  float G = GeometrySmith(normal, viewDir, L, roughness);
  vec3 F = fresnelSchlick(max(dot(H, viewDir), 0.0), specularColor);

  vec3 kS = F;
  vec3 kD = vec3(1.0) - kS;
  kD *= 1.0 - metallic;

  vec3 numerator = NDF * G * F;
  float denominator = max(4.0 * max(dot(normal, viewDir), 0.0) * NdotL, 0.0001);
  vec3 specular = numerator / denominator;

  return (kD * albedo / PI + specular) * radiance * NdotL;
}

void
main()
{
  // Cache G-buffer samples (single vec4 read instead of separate RGB and A
  // reads)
  vec4 positionAo = texture(gPositionAo, texCoords);
  vec4 normalMetal = texture(gNormalMetal, texCoords);
  vec4 albedoSpecRough = texture(gAlbedoSpecRough, texCoords);

  vec3 fragPos = positionAo.rgb;
  vec3 normal = normalMetal.rgb;

  // Skip pixels with no geometry (zero normal = uninitialized G-buffer pixel)
  // This prevents cubemap IBL from bleeding through where nothing was rendered
  float normalLen = length(normal);
  if (normalLen < 0.001) {
    FragColor = vec4(0.0, 0.0, 0.0, 0.0);
    return;
  }
  // Normalize in case of slight denormalization
  normal = normal / normalLen;

  vec3 albedo = pow(albedoSpecRough.rgb, vec3(2.2)); // sRGB to linear
  vec3 emissive = texture(gEmissive, texCoords).rgb;
  float ao = positionAo.a;
  float metallic = normalMetal.a;
  float roughness = albedoSpecRough.a;

  vec3 viewDir = normalize(cameraPosition.xyz - fragPos);
  vec3 reflection = reflect(-viewDir, normal);

  // Cache commonly used values
  float NdotV = max(dot(normal, viewDir), 0.0);
  vec3 specularColor = mix(vec3(0.04), albedo, metallic);

  // reflectance equation. A sun with zero intensity is skipped, as in
  // ShadowPass.
  vec3 Lo = vec3(0.0);
  if (dirLightColor.w > 0.0) {
    Lo = CalcDirectionalLightPBR(fragPos,
                                 viewDir,
                                 normal,
                                 roughness,
                                 metallic,
                                 specularColor,
                                 albedo);
  }

  int numPointLights = lightConfig.x;
  for (int i = 0; i < numPointLights; i++) {
    // calculate distance between light source and current fragment
    float distance = length(pointLights[i].positionRadius.xyz - fragPos);
    if (distance < pointLights[i].positionRadius.w) { // w = radius
      Lo += CalcPointLightPBR(pointLights[i],
                              fragPos,
                              viewDir,
                              normal,
                              roughness,
                              metallic,
                              specularColor,
                              albedo);
    }
  }

  // ambient lighting (we now use IBL as the ambient term)
  vec3 F = fresnelSchlickRoughness(NdotV, specularColor, roughness);
  vec3 kS = F;
  vec3 kD = 1.0 - kS;
  kD *= 1.0 - metallic;

  vec3 irradiance = texture(irradianceMap, normal).rgb;
  vec3 diffuse = irradiance * albedo;

  // sample both the pre-filter map and the BRDF lut and combine them together
  // as per the Split-Sum approximation to get the IBL specular part.
  const float MAX_REFLECTION_LOD = 4.0;
  vec3 prefilteredColor =
    textureLod(prefilterMap, reflection, roughness * MAX_REFLECTION_LOD).rgb;
  vec2 brdf = texture(brdfLUT, vec2(NdotV, roughness)).rg;
  vec3 specular = prefilteredColor * (F * brdf.x + brdf.y);

  vec3 ambient = (kD * diffuse + specular) * ao * dirLightDirection.w;

  vec3 color = ambient + Lo;

  int debugView = lightConfig.y;
  if (debugView == 0) {
    FragColor = vec4(vec3(color) + emissive, 1.0);
  } else if (debugView == 1) {
    FragColor = vec4(vec3(albedo), 1.0);
  } else if (debugView == 2) {
    FragColor = vec4(vec3(normal), 1.0);
  } else if (debugView == 3) {
    FragColor = vec4(vec3(ao), 1.0);
  } else if (debugView == 4) {
    FragColor = vec4(vec3(emissive), 1.0);
  } else if (debugView == 5) {
    FragColor = vec4(vec3(metallic), 1.0);
  } else if (debugView == 6) {
    FragColor = vec4(vec3(roughness), 1.0);
  } else if (debugView == 7) {
    // Cascade visualization
    vec4 viewPos = viewMatrix * vec4(fragPos, 1.0);
    float viewDepth = abs(viewPos.z);

    vec3 cascadeColor = vec3(1.0, 0.0, 0.0); // Red = cascade 0
    if (viewDepth > cascadeSplits.z) {
      cascadeColor = vec3(0.0, 1.0, 1.0); // Cyan = cascade 3
    } else if (viewDepth > cascadeSplits.y) {
      cascadeColor = vec3(0.0, 0.0, 1.0); // Blue = cascade 2
    } else if (viewDepth > cascadeSplits.x) {
      cascadeColor = vec3(0.0, 1.0, 0.0); // Green = cascade 1
    }

    FragColor = vec4(cascadeColor, 1.0);
  }
}
