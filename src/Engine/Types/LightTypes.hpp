#ifndef LIGHTTYPES_H_
#define LIGHTTYPES_H_

struct BaseLight
{
  glm::vec3 color = glm::vec3(0.0f);
};
struct DirectionalLight : public BaseLight
{
  glm::vec3 direction = glm::vec3(0.0);
  float intensity = 1.0f;
};
struct PointLight : public BaseLight
{
  glm::vec3 position = glm::vec3(0.0);
  float constant;
  float linear;
  float quadratic;
  // Distance at which the light fades out completely; 0 derives one from the
  // colour and attenuation. Lighting, culling and the shadow far plane use it.
  float radius = 0.0f;
  bool castShadows = false;
  // Layer group in the point shadow map array, assigned by ShadowPass each
  // frame; -1 when the light has no shadow map.
  i32 shadowSlot = -1;
};

#endif // LIGHTTYPES_H_
