#include "ShadowPass.hpp"
#include "ECS/Components/CameraComponent.hpp"
#include "ECS/Components/GraphicsComponent.hpp"
#include "ECS/Components/LightingComponent.hpp"
#include "ECS/Components/PositionComponent.hpp"
#include "LightingUtil.hpp"

#include "ECS/ECSManager.hpp"
#include "ECS/Systems/CameraSystem.hpp"
#include "RenderPasses/RenderPass.hpp"
#include <ECS/Components/AnimationComponent.hpp>
#include <Graphics/CommandBuffer.hpp>
#include <Graphics/GraphicsDevice.hpp>
#include <Graphics/RenderResources.hpp>
#include <RenderPasses/FrameGraph.hpp>
#include <RenderPasses/SkinningGather.hpp>
#include <Rendering/SkeletonPose.hpp>
#include <unordered_map>

namespace {

struct InstanceKey
{
  GraphicsObject* obj;
  u32 nodeIdx;
  u32 primIdx;
  bool skinned;

  bool operator==(const InstanceKey&) const = default;
};

struct InstanceKeyHash
{
  size_t operator()(const InstanceKey& key) const
  {
    auto h1 = std::hash<void*>{}(key.obj);
    auto h2 = std::hash<u32>{}(key.nodeIdx);
    auto h3 = std::hash<u32>{}(key.primIdx);
    auto h4 = std::hash<bool>{}(key.skinned);
    return h1 ^ (h2 << 16) ^ (h3 << 32) ^ (h4 << 48);
  }
};

struct DrawGroup
{
  InstanceKey key;
  u32 offset;
  u32 count;
};

// Point light shadow faces, in the order of their layers. Must match
// kFaceDir / kFaceUp in pbrLight.frag.
const std::array<glm::vec3, 6> kPointFaceDir = {
  glm::vec3(1, 0, 0),  glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0),
  glm::vec3(0, -1, 0), glm::vec3(0, 0, 1),  glm::vec3(0, 0, -1)
};
const std::array<glm::vec3, 6> kPointFaceUp = {
  glm::vec3(0, -1, 0), glm::vec3(0, -1, 0), glm::vec3(0, 0, 1),
  glm::vec3(0, 0, -1), glm::vec3(0, -1, 0), glm::vec3(0, -1, 0)
};

// Shadow shader only uses locations 0, 4, 5 for mesh data, but the VBO is
// the same interleaved format as the geometry pass (72 bytes).
constexpr u32 kMeshVertexStride = 72;
constexpr u32 kInstanceStride = sizeof(InstanceData);

} // namespace

ShadowPass::ShadowPass()
  : RenderPass("ShadowPass",
               "resources/Shaders/shadow.vert",
               "resources/Shaders/shadow.frag")
{
  auto& resources = gfx::RenderResources::getInstance();
  auto& device = gfx::GraphicsDevice::getInstance();

  // Create UBO for cascade data through RenderResources
  // Size: 4 mat4 + 1 vec4 + 1 ivec4 = 288 bytes, binding point 0
  constexpr u32 kCascadeUBOSize = 288;
  resources.createUniformBuffer("cascadeUBO", kCascadeUBOSize, 0);

  // Create FBO through new RenderResources system (bare FBO, attachments
  // managed separately)
  resources.createBareFramebuffer("depthMapFbo");

  // Create cascaded shadow map array through new RenderResources system
  // This is read by LightPass
  gfx::TextureCreateInfo shadowInfo{};
  shadowInfo.width = SHADOW_MAP_SIZE;
  shadowInfo.height = SHADOW_MAP_SIZE;
  shadowInfo.depthOrLayers = NUM_CASCADES;
  shadowInfo.format = gfx::PixelFormat::Depth24;
  shadowInfo.mipLevels = 1;
  shadowInfo.debugName = "depthMapArray";
  resources.createTexture2DArray("depthMapArray", shadowInfo);
  m_useNewResources = true;

  // Shadow comparison mode is handled by RenderResources::getShadowSampler()
  // which is bound in LightPass when sampling the shadow map

  // Attach first cascade layer for initial setup (will be rebound per cascade)
  resources.setFramebufferDepthAttachment("depthMapFbo", "depthMapArray", 0, 0);

  // No color attachments for depth-only FBO
  std::array<u32, 0> noColorAttachments = {};
  resources.setDrawBuffers("depthMapFbo", noColorAttachments);

  // Set read buffer to none for depth-only FBO
  resources.bindFramebuffer("depthMapFbo");
  resources.setReadBuffer(std::nullopt); // GL_NONE

  if (!resources.isFramebufferComplete("depthMapFbo")) {
    std::cout << "FB error, status: depthMapFbo incomplete\n";
  }
  resources.bindDefaultFramebuffer();

  // Cache uniform locations for CommandBuffer use
  useShader();
  m_lightSpaceMatrixLoc =
    device.getUniformLocation(getShaderId(), "lightSpaceMatrix");
  m_isSkinnedLoc = device.getUniformLocation(getShaderId(), "is_skinned");

  // Set jointMats sampler uniform to texture unit 5 (for skinning)
  constexpr i32 kJointMatsUnit = 5;
  device.setUniformInt(device.getUniformLocation(getShaderId(), "jointMats"),
                       kJointMatsUnit);

  // Pipeline with full instanced vertex layout (same as GeometryPass).
  // Binding 0: mesh vertex data (per-vertex, stride 72)
  // Binding 1: instance model matrix (per-instance, stride 64)
  std::array<gfx::VertexBinding, 2> pipeBindings = {
    { { .binding = 0, .stride = kMeshVertexStride, .perInstance = false },
      { .binding = 1, .stride = kInstanceStride, .perInstance = true } }
  };
  // Shadow shader only reads POSITION(0), JOINTS_0(4), WEIGHTS_0(5) from mesh,
  // but we define all 6 mesh attributes to match the interleaved VBO layout.
  std::array<gfx::VertexAttribute, 8> pipeAttribs = { {
    { .location = 0,
      .binding = 0,
      .offset = 0,
      .format = gfx::PixelFormat::RGB32F }, // position
    { .location = 1,
      .binding = 0,
      .offset = 12,
      .format = gfx::PixelFormat::RGB32F }, // normal
    { .location = 2,
      .binding = 0,
      .offset = 24,
      .format = gfx::PixelFormat::RGBA32F }, // tangent
    { .location = 3,
      .binding = 0,
      .offset = 40,
      .format = gfx::PixelFormat::RG32F }, // texcoord
    { .location = 4,
      .binding = 0,
      .offset = 48,
      .format = gfx::PixelFormat::RGBA16 }, // joints
    { .location = 5,
      .binding = 0,
      .offset = 56,
      .format = gfx::PixelFormat::RGBA32F }, // weights
    { .location = 6,
      .binding = 1,
      .offset = 0,
      .format = gfx::PixelFormat::MAT4F }, // modelMatrix
    { .location = 10,
      .binding = 1,
      .offset = offsetof(InstanceData, jointOffset),
      .format = gfx::PixelFormat::R32F }, // jointOffset
  } };
  gfx::PipelineCreateInfo pipeInfo{};
  pipeInfo.shaderProgram = getShaderId();
  pipeInfo.vertexBindings = pipeBindings;
  pipeInfo.vertexAttributes = pipeAttribs;
  pipeInfo.topology = gfx::PrimitiveTopology::Triangles;
  pipeInfo.depthStencil.depthTestEnable = true;
  pipeInfo.depthStencil.depthWriteEnable = true;
  pipeInfo.depthStencil.depthCompareOp = gfx::CompareOp::Less;
  pipeInfo.blend.attachments[0].blendEnable = false;
  pipeInfo.rasterizer.cullMode = gfx::CullMode::Back;
  pipeInfo.debugName = "ShadowPassPipeline";
  m_pipeline = resources.createPipeline("ShadowPassPipeline", pipeInfo);

  // Point lights render back faces only (front faces culled): occluders
  // here are closed blocks, so the depth stored is the far side of each one
  // and the lit faces never self-shadow.
  pipeInfo.rasterizer.cullMode = gfx::CullMode::Front;
  pipeInfo.debugName = "PointShadowPipeline";
  m_pointPipeline = resources.createPipeline("PointShadowPipeline", pipeInfo);

  gfx::TextureCreateInfo pointInfo{};
  pointInfo.width = LightingUtil::kPointShadowMapSize;
  pointInfo.height = LightingUtil::kPointShadowMapSize;
  pointInfo.depthOrLayers = LightingUtil::kMaxShadowedPointLights * 6;
  pointInfo.format = gfx::PixelFormat::Depth16;
  pointInfo.mipLevels = 1;
  pointInfo.debugName = "pointShadowArray";
  resources.createTexture2DArray("pointShadowArray", pointInfo);

  // Create instance buffer
  gfx::BufferCreateInfo instanceBufInfo{};
  instanceBufInfo.size =
    static_cast<u64>(kInitialInstanceCapacity) * kInstanceStride;
  instanceBufInfo.usage = gfx::BufferUsage::Vertex | gfx::BufferUsage::Dynamic;
  instanceBufInfo.debugName = "ShadowInstanceBuffer";
  m_instanceBuffer = device.createBuffer(instanceBufInfo);
  m_instanceBufferCapacity = kInitialInstanceCapacity;

  instanceBufInfo.debugName = "PointShadowInstanceBuffer";
  m_pointInstanceBuffer = device.createBuffer(instanceBufInfo);
  m_pointInstanceCapacity = kInitialInstanceCapacity;
}

void
ShadowPass::Init(FrameGraph& fGraph)
{
  fGraph.getPass(PassId::kLight)->addTexture("depthMapArray");
  fGraph.getPass(PassId::kLight)->addTexture("pointShadowArray");
}

void
ShadowPass::Record(ECSManager& eManager)
{
  auto& resources = gfx::RenderResources::getInstance();
  auto& device = gfx::GraphicsDevice::getInstance();

  // Get camera for cascade calculation
  auto cam = CameraSystem::getInstance().getMainCameraComponent();

  gfx::CommandBuffer* cmd = getCommandBuffer();
  if (cmd == nullptr || cam == nullptr) {
    return;
  }

  // Get directional light
  glm::vec3 lightDirection(0.0f, -1.0f, 0.0f);
  bool hasSun = false;

  eManager.each<LightingComponent>(
    [&](Entity /*entity*/, LightingComponent& lightComp) {
      if (lightComp.type == LightingComponent::TYPE::DIRECTIONAL) {
        auto& light = static_cast<DirectionalLight&>(*lightComp.light);
        lightDirection = light.direction;
        hasSun = light.intensity > 0.0f && glm::length(light.direction) > 0.0f;
        return;
      }
    });

  // No sun: skip the cascades, as pbrLight.frag skips sun shading.
  if (!hasSun) {
    recordPointShadows(eManager, *cmd);
    return;
  }

  // Calculate cascade splits and matrices
  constexpr float kLambdaSplit = 0.5f;
  m_cascadeConfig.calculateSplitDistances(
    cam->m_near,
    std::min(cam->m_far, LightingUtil::CascadeConfig::MAX_SHADOW_DISTANCE),
    kLambdaSplit);
  m_cascadeConfig.calculateCascadeMatrices(lightDirection,
                                           cam->m_position,
                                           cam->m_viewMatrix,
                                           cam->m_ProjectionMatrix);

  // Update UBO with cascade data
  struct CascadeUBO
  {
    std::array<glm::mat4, NUM_CASCADES> lightSpaceMatrices;
    glm::vec4 cascadeSplits;
    glm::ivec4 config;
  } uboData;

  std::copy(std::begin(m_cascadeConfig.lightSpaceMatrices),
            std::end(m_cascadeConfig.lightSpaceMatrices),
            std::begin(uboData.lightSpaceMatrices));

  // w is unused: there are three cascades, and z is where shadows end.
  uboData.cascadeSplits = glm::vec4(m_cascadeConfig.cascadeSplits[0],
                                    m_cascadeConfig.cascadeSplits[1],
                                    m_cascadeConfig.cascadeSplits[2],
                                    0.0f);
  uboData.config = glm::ivec4(NUM_CASCADES, SHADOW_MAP_SIZE, 0, 0);

  // Update cascade UBO through RenderResources
  resources.updateUniformBuffer("cascadeUBO", &uboData, sizeof(CascadeUBO));

#if !defined(EMSCRIPTEN) && !defined(NDEBUG)
  cmd->pushDebugGroup("Shadow Pass CSM");
#endif

  // Gather & upload this frame's joint matrices once (memoized — a no-op if
  // GeometryPass already ran it). Reused across all cascades below rather
  // than re-uploaded per cascade.
  const auto& frameSkinning = gatherAndUploadFrameSkinning(eManager);

  // Group every drawable node/primitive for instancing, once for all
  // cascades. Skinned entities take part too: their differing skeletons are
  // addressed through the per-instance jointOffset.
  // Kept between frames so the per-group vectors keep their capacity.
  static thread_local std::
    unordered_map<InstanceKey, std::vector<InstanceData>, InstanceKeyHash>
      instanceGroups;
  for (auto& [key, list] : instanceGroups) {
    list.clear();
  }

  eManager.each<GraphicsComponent>([&](Entity entity,
                                       GraphicsComponent& gfxComp) {
    auto* posComp = eManager.getComponent<PositionComponent>(entity);
    auto* obj = gfxComp.m_grapObj.get();
    if (!obj) {
      return;
    }

    glm::mat4 entityModel =
      posComp ? glm::translate(glm::mat4(1.0f), posComp->position) *
                  glm::mat4_cast(posComp->rotation) *
                  glm::scale(glm::mat4(1.0f), posComp->scale)
              : glm::identity<glm::mat4>();

    // Node transforms come from this entity's own pose when it has one —
    // the GraphicsObject is shared between entities using the same model.
    auto* animComp = eManager.getComponent<AnimationComponent>(entity);
    SkeletonPose* pose =
      (animComp && animComp->pose.isBound()) ? &animComp->pose : nullptr;

    for (u32 nodeIdx = 0; nodeIdx < obj->p_numNodes; nodeIdx++) {
      if (obj->p_nodes[nodeIdx].mesh < 0) {
        continue;
      }

      const bool isSkinned = obj->p_nodes[nodeIdx].skin >= 0;

      InstanceData inst{};
      if (isSkinned) {
        // Skinning already encodes node-to-world.
        inst.modelMatrix = entityModel;
        inst.jointOffset =
          static_cast<float>(findJointOffset(frameSkinning, entity, nodeIdx));
      } else {
        glm::mat4 nodeMat = pose
                              ? pose->getMatrix(*obj, static_cast<i32>(nodeIdx))
                              : obj->getMatrix(nodeIdx);
        inst.modelMatrix = entityModel * nodeMat;
        inst.jointOffset = 0.0f;
      }

      Mesh& mesh = obj->p_meshes[obj->p_nodes[nodeIdx].mesh];
      for (u32 primIdx = 0; primIdx < mesh.numPrims; primIdx++) {
        instanceGroups[{ obj, nodeIdx, primIdx, isSkinned }].push_back(inst);
      }
    }
  });

  // Build contiguous instance buffer and draw groups
  static thread_local std::vector<InstanceData> allInstances;
  static thread_local std::vector<DrawGroup> drawGroups;
  allInstances.clear();
  drawGroups.clear();

  // Groups nothing used this frame are dropped (their model may be gone).
  std::erase_if(instanceGroups,
                [](const auto& entry) { return entry.second.empty(); });
  for (auto& [key, instances] : instanceGroups) {
    drawGroups.push_back({ key,
                           static_cast<u32>(allInstances.size()),
                           static_cast<u32>(instances.size()) });
    allInstances.insert(allInstances.end(), instances.begin(), instances.end());
  }

  // Upload all instance data (shared across all cascades)
  if (!allInstances.empty()) {
    auto totalSize = static_cast<u32>(allInstances.size()) * kInstanceStride;

    if (static_cast<u32>(allInstances.size()) > m_instanceBufferCapacity) {
      device.destroyBuffer(m_instanceBuffer);
      m_instanceBufferCapacity = static_cast<u32>(allInstances.size()) * 2;
      gfx::BufferCreateInfo info{};
      info.size = static_cast<u64>(m_instanceBufferCapacity) * kInstanceStride;
      info.usage = gfx::BufferUsage::Vertex | gfx::BufferUsage::Dynamic;
      info.debugName = "ShadowInstanceBuffer";
      m_instanceBuffer = device.createBuffer(info);
    }

    device.updateBuffer(m_instanceBuffer, 0, allInstances.data(), totalSize);
  }

  // Get FBO and texture handles for CommandBuffer commands
  gfx::FramebufferId depthMapFbo = resources.getFramebuffer("depthMapFbo");
  gfx::TextureId depthMapArray = resources.getTexture("depthMapArray");

  // Set viewport for all cascades
  gfx::Viewport viewport{};
  viewport.x = 0;
  viewport.y = 0;
  viewport.width = static_cast<float>(SHADOW_MAP_SIZE);
  viewport.height = static_cast<float>(SHADOW_MAP_SIZE);
  viewport.minDepth = 0.0f;
  viewport.maxDepth = 1.0f;

  // Render each cascade
  for (u32 cascade = 0; cascade < NUM_CASCADES; ++cascade) {
    // Attach this cascade's layer to the framebuffer
    cmd->setFramebufferDepthAttachment(depthMapFbo, depthMapArray, 0, cascade);

    // Begin render pass (clears depth)
    gfx::RenderPassBeginInfo passInfo{};
    passInfo.framebuffer = depthMapFbo;
    passInfo.clearDepth = 1.0f;
    passInfo.clearStencil = 0;
    passInfo.colorAttachmentCount = 0;
    passInfo.clearColor = false;
    passInfo.clearDepthStencil = true;
    cmd->beginRenderPass(passInfo);

    // Bind pipeline
    cmd->bindPipeline(m_pipeline);

    // Set viewport
    cmd->setViewport(viewport);

    // Set light space matrix for this cascade
    cmd->setUniform(m_lightSpaceMatrixLoc,
                    m_cascadeConfig.lightSpaceMatrices[cascade]);

    // Instanced draws. Skinned and non-skinned groups both go through
    // here; only the is_skinned uniform differs between them.
    constexpr u32 kJointMatsUnit = 5;
    bool lastSkinned = false;
    cmd->setUniform(m_isSkinnedLoc, 0);

    for (auto& group : drawGroups) {
      auto* obj = group.key.obj;
      Mesh& mesh = obj->p_meshes[obj->p_nodes[group.key.nodeIdx].mesh];
      Primitive& prim = mesh.m_primitives[group.key.primIdx];

      if (group.key.skinned != lastSkinned) {
        cmd->setUniform(m_isSkinnedLoc, group.key.skinned ? 1 : 0);
        lastSkinned = group.key.skinned;
      }
      if (group.key.skinned) {
        cmd->bindTextureByName(
          kJointMatsUnit, "jointMats", resources.getLinearClampSampler());
      }

      // Bind per-primitive VAO (handles binding 0 with correct
      // stride/offsets). Binding 1 (instance data) falls through to the
      // pipeline's vertex layout.
      cmd->bindVertexArray(prim.m_vaoId);
      cmd->bindVertexBuffer(0, prim.m_vboId);
      cmd->bindVertexBuffer(
        1, m_instanceBuffer, static_cast<u64>(group.offset) * kInstanceStride);

      if (device.isValid(prim.m_eboId)) {
        cmd->bindIndexBuffer(prim.m_eboId, 0, prim.m_indexType);
        cmd->drawIndexed(prim.m_count, group.count, prim.m_offset);
      } else {
        cmd->draw(prim.m_count, group.count);
      }
    }

    cmd->endRenderPass();
  }

  recordPointShadows(eManager, *cmd);

#if !defined(EMSCRIPTEN) && !defined(NDEBUG)
  cmd->popDebugGroup();
#endif
}

void
ShadowPass::recordPointShadows(ECSManager& eManager, gfx::CommandBuffer& cmd)
{
  auto& resources = gfx::RenderResources::getInstance();
  auto& device = gfx::GraphicsDevice::getInstance();
  constexpr u32 kSlots = LightingUtil::kMaxShadowedPointLights;

  const std::vector<glm::vec4> changes = eManager.takeStaticShadowChanges();
  auto touchedByChange = [&](const glm::vec3& lightPos, float radius) {
    for (const glm::vec4& change : changes) {
      if (change.w < 0.0f ||
          glm::distance(glm::vec3(change), lightPos) <= radius + change.w) {
        return true;
      }
    }
    return false;
  };

  // Match this frame's shadowed lights to slots. A light keeps its slot (and
  // its rendered map) for as long as it stays shadowed; new lights take any
  // slot no current light holds.
  std::array<bool, kSlots> claimed{};
  std::array<bool, kSlots> dirty{};
  std::vector<std::pair<Entity, PointLight*>> unassigned;

  eManager.each<LightingComponent>(
    [&](Entity entity, LightingComponent& lightComp) {
      if (lightComp.type != LightingComponent::TYPE::POINT) {
        return;
      }
      auto& light = static_cast<PointLight&>(*lightComp.light);
      light.shadowSlot = -1;
      if (!light.castShadows) {
        return;
      }
      for (u32 s = 0; s < kSlots; s++) {
        auto& slot = m_pointSlots[s];
        if (!claimed[s] && slot.light == &light && slot.entity == entity) {
          claimed[s] = true;
          light.shadowSlot = static_cast<i32>(s);
          dirty[s] = slot.position != light.position ||
                     slot.radius != LightingUtil::pointLightRadius(light) ||
                     touchedByChange(slot.position, slot.radius);
          return;
        }
      }
      unassigned.emplace_back(entity, &light);
    });

  u32 freeSlot = 0;
  for (auto [entity, light] : unassigned) {
    while (freeSlot < kSlots && claimed[freeSlot]) {
      freeSlot++;
    }
    if (freeSlot == kSlots) {
      break; // More shadowed lights than slots: the rest go unshadowed.
    }
    claimed[freeSlot] = true;
    dirty[freeSlot] = true;
    m_pointSlots[freeSlot].entity = entity;
    m_pointSlots[freeSlot].light = light;
    light->shadowSlot = static_cast<i32>(freeSlot);
  }

  bool anyDirty = false;
  for (u32 s = 0; s < kSlots; s++) {
    if (!claimed[s]) {
      m_pointSlots[s] = {};
    } else if (dirty[s]) {
      m_pointSlots[s].position = m_pointSlots[s].light->position;
      m_pointSlots[s].radius =
        LightingUtil::pointLightRadius(*m_pointSlots[s].light);
      anyDirty = true;
    }
  }
  if (!anyDirty) {
    return;
  }

  // Static casters, grouped for instancing. Skinned meshes are never static.
  std::unordered_map<InstanceKey, std::vector<InstanceData>, InstanceKeyHash>
    groups;
  eManager.each<GraphicsComponent>(
    [&](Entity entity, GraphicsComponent& gfxComp) {
      auto* obj = gfxComp.m_grapObj.get();
      if (!gfxComp.staticShadowCaster || !obj) {
        return;
      }
      auto* posComp = eManager.getComponent<PositionComponent>(entity);
      glm::mat4 entityModel =
        posComp ? glm::translate(glm::mat4(1.0f), posComp->position) *
                    glm::mat4_cast(posComp->rotation) *
                    glm::scale(glm::mat4(1.0f), posComp->scale)
                : glm::identity<glm::mat4>();
      for (u32 nodeIdx = 0; nodeIdx < obj->p_numNodes; nodeIdx++) {
        if (obj->p_nodes[nodeIdx].mesh < 0 || obj->p_nodes[nodeIdx].skin >= 0) {
          continue;
        }
        InstanceData inst{};
        inst.modelMatrix = entityModel * obj->getMatrix(nodeIdx);
        Mesh& mesh = obj->p_meshes[obj->p_nodes[nodeIdx].mesh];
        for (u32 primIdx = 0; primIdx < mesh.numPrims; primIdx++) {
          groups[{ obj, nodeIdx, primIdx, false }].push_back(inst);
        }
      }
    });

  std::vector<InstanceData> instances;
  std::vector<DrawGroup> draws;
  for (auto& [key, list] : groups) {
    draws.push_back({ key,
                      static_cast<u32>(instances.size()),
                      static_cast<u32>(list.size()) });
    instances.insert(instances.end(), list.begin(), list.end());
  }
  if (instances.size() > m_pointInstanceCapacity) {
    device.destroyBuffer(m_pointInstanceBuffer);
    m_pointInstanceCapacity = static_cast<u32>(instances.size()) * 2;
    gfx::BufferCreateInfo info{};
    info.size = static_cast<u64>(m_pointInstanceCapacity) * kInstanceStride;
    info.usage = gfx::BufferUsage::Vertex | gfx::BufferUsage::Dynamic;
    info.debugName = "PointShadowInstanceBuffer";
    m_pointInstanceBuffer = device.createBuffer(info);
  }
  if (!instances.empty()) {
    device.updateBuffer(m_pointInstanceBuffer,
                        0,
                        instances.data(),
                        static_cast<u32>(instances.size()) * kInstanceStride);
  }

  gfx::FramebufferId fbo = resources.getFramebuffer("depthMapFbo");
  gfx::TextureId shadowArray = resources.getTexture("pointShadowArray");
  gfx::Viewport viewport{};
  viewport.width = static_cast<float>(LightingUtil::kPointShadowMapSize);
  viewport.height = static_cast<float>(LightingUtil::kPointShadowMapSize);
  viewport.minDepth = 0.0f;
  viewport.maxDepth = 1.0f;

  for (u32 s = 0; s < kSlots; s++) {
    if (!dirty[s]) {
      continue;
    }
    const glm::vec3 pos = m_pointSlots[s].position;
    const glm::mat4 proj = glm::perspective(glm::radians(90.0f),
                                            1.0f,
                                            LightingUtil::kPointShadowNear,
                                            m_pointSlots[s].radius);
    for (u32 face = 0; face < 6; face++) {
      cmd.setFramebufferDepthAttachment(fbo, shadowArray, 0, s * 6 + face);

      gfx::RenderPassBeginInfo passInfo{};
      passInfo.framebuffer = fbo;
      passInfo.clearDepth = 1.0f;
      passInfo.colorAttachmentCount = 0;
      passInfo.clearColor = false;
      passInfo.clearDepthStencil = true;
      cmd.beginRenderPass(passInfo);
      cmd.bindPipeline(m_pointPipeline);
      cmd.setViewport(viewport);
      cmd.setUniform(
        m_lightSpaceMatrixLoc,
        proj * glm::lookAt(pos, pos + kPointFaceDir[face], kPointFaceUp[face]));
      cmd.setUniform(m_isSkinnedLoc, 0);

      for (auto& group : draws) {
        Mesh& mesh =
          group.key.obj
            ->p_meshes[group.key.obj->p_nodes[group.key.nodeIdx].mesh];
        Primitive& prim = mesh.m_primitives[group.key.primIdx];
        cmd.bindVertexArray(prim.m_vaoId);
        cmd.bindVertexBuffer(0, prim.m_vboId);
        cmd.bindVertexBuffer(1,
                             m_pointInstanceBuffer,
                             static_cast<u64>(group.offset) * kInstanceStride);
        if (device.isValid(prim.m_eboId)) {
          cmd.bindIndexBuffer(prim.m_eboId, 0, prim.m_indexType);
          cmd.drawIndexed(prim.m_count, group.count, prim.m_offset);
        } else {
          cmd.draw(prim.m_count, group.count);
        }
      }
      cmd.endRenderPass();
    }
  }
}

void
ShadowPass::setViewport(u32 w, u32 h)
{
  m_width = w;
  m_height = h;

  // Note: Shadow map resolution is fixed at SHADOW_MAP_SIZE, not viewport
  // size No need to recreate the texture - it's allocated with immutable
  // storage
}
