#ifndef SHADOWPASS_H_
#define SHADOWPASS_H_

#include "RenderPasses/LightingUtil.hpp"
#include "RenderPasses/RenderPass.hpp"

class ShadowPass final : public RenderPass
{
public:
  ShadowPass();
  ~ShadowPass() override = default;
  void Record(ECSManager& eManager) override;
  void setViewport(u32 w, u32 h) override;
  void Init(FrameGraph& fGraph) override;

private:
  static constexpr u32 NUM_CASCADES = LightingUtil::CascadeConfig::NUM_CASCADES;
  static constexpr u32 SHADOW_MAP_SIZE =
    LightingUtil::CascadeConfig::SHADOW_MAP_SIZE;

  // Note: cascadeUBO is now managed by RenderResources
  LightingUtil::CascadeConfig m_cascadeConfig;

  // Cached uniform locations for CommandBuffer use
  i32 m_lightSpaceMatrixLoc{ -1 };
  i32 m_isSkinnedLoc{ -1 };

  // Pipeline for CommandBuffer rendering
  gfx::PipelineId m_pipeline{};

  // Instanced rendering (batched non-skinned entities)
  gfx::BufferId m_instanceBuffer{};
  u32 m_instanceBufferCapacity{ 0 };
  static constexpr u32 kInitialInstanceCapacity = 256;

  // Point light shadows: each shadowed light owns a slot of six layers in
  // "pointShadowArray". A slot is re-rendered only when its light moves or a
  // static caster within its radius changes, so fixed lamps cost nothing
  // per frame.
  struct PointShadowSlot
  {
    Entity entity{ 0 };
    const PointLight* light{ nullptr };
    glm::vec3 position{ 0.0f };
    float radius{ 0.0f };
  };
  void recordPointShadows(ECSManager& eManager, gfx::CommandBuffer& cmd);

  std::array<PointShadowSlot, LightingUtil::kMaxShadowedPointLights>
    m_pointSlots{};
  gfx::PipelineId m_pointPipeline{};
  gfx::BufferId m_pointInstanceBuffer{};
  u32 m_pointInstanceCapacity{ 0 };
};

#endif // SHADOWPASS_H_
