#include "FrameGraph.hpp"
#ifndef NDEBUG
#include <Profiler.hpp>
#endif
#include <ECS/Systems/CameraSystem.hpp>
#include <ECS/Systems/PhysicsSystem.hpp>
#include <Graphics/GraphicsDevice.hpp>
#include <Graphics/RenderResources.hpp>
#include <RenderPasses/BloomPass.hpp>
#include <RenderPasses/CubeMapPass.hpp>
#include <RenderPasses/DebugPass.hpp>
#include <RenderPasses/FxaaPass.hpp>
#include <RenderPasses/GeometryPass.hpp>
#include <RenderPasses/LightPass.hpp>
#include <RenderPasses/ParticlePass.hpp>
#include <RenderPasses/ShadowPass.hpp>
#include <RenderPasses/SkinningGather.hpp>

FrameGraph::FrameGraph()
{
  auto& device = gfx::GraphicsDevice::getInstance();
  device.clearColor(std::nullopt, glm::vec4(0.2f, 0.3f, 0.3f, 1.0f));
  device.setLineWidth(
    0.5f); // Sets line width of things like wireframe and draw lines
  device.setColorMask(true, true, true, true);

  // This is not what controls render order, check PassId in header instead.
  m_renderPass[static_cast<size_t>(PassId::kShadow)] =
    std::make_unique<ShadowPass>();
  m_renderPass[static_cast<size_t>(PassId::kGeom)] =
    std::make_unique<GeometryPass>();
  m_renderPass[static_cast<size_t>(PassId::kLight)] =
    std::make_unique<LightPass>();
  m_renderPass[static_cast<size_t>(PassId::kParticle)] =
    std::make_unique<ParticlePass>();
  m_renderPass[static_cast<size_t>(PassId::kCube)] =
    std::make_unique<CubeMapPass>();
  m_renderPass[static_cast<size_t>(PassId::kBloom)] =
    std::make_unique<BloomPass>();
  m_renderPass[static_cast<size_t>(PassId::kFxaa)] =
    std::make_unique<FxaaPass>();

#if !defined(EMSCRIPTEN) && !defined(NDEBUG)
  m_renderPass[static_cast<size_t>(PassId::kDebug)] =
    std::make_unique<DebugPass>();
#endif

  for (auto& p : m_renderPass) {
    p->Init(*this);
  }
  setViewport(m_width, m_height);
}

void
FrameGraph::draw(ECSManager& eManager)
{
  auto& resources = gfx::RenderResources::getInstance();
  auto& device = gfx::GraphicsDevice::getInstance();

  resources.clearColor(std::nullopt, 0.0f, 0.0f, 0.0f, 0.0f);
  resources.clearDepth(1.0f);
  resources.clearStencil(0);
  resources.setViewportRect(0, 0, m_width, m_height);

  // Every pass needs a main camera; with none (e.g. a menu before any scene
  // is set up) leave the cleared frame for the UI to draw over.
  if (CameraSystem::getInstance().getMainCameraComponent() == nullptr) {
    return;
  }

  resetFrameSkinningGather();

  // Two-phase rendering: record all pass commands first, then batch submit.
  // Self-submitting passes (e.g. BloomPass) manage their own submission
  // because they need mid-frame CPU work between submits.
  std::vector<gfx::CommandBufferId> pendingBuffers;
  pendingBuffers.reserve(static_cast<size_t>(PassId::kNumPasses));

#ifndef NDEBUG
  static constexpr std::string_view kPassNames[] = {
    "Shadow", "Geometry", "Light", "CubeMap", "Particle", "Bloom", "FXAA",
#if !defined(EMSCRIPTEN)
    "Debug",
#endif
  };
  size_t passIdx = 0;
#endif

  for (const auto& pass : m_renderPass) {
#ifndef NDEBUG
    if (m_profiler)
      m_profiler->beginSection(kPassNames[passIdx],
                               SectionCategory::kRenderPass);
#endif
    if (pass->selfSubmitting()) {
      // Flush any pending command buffers before this pass executes,
      // since it may depend on their results.
      if (!pendingBuffers.empty()) {
        device.submit(pendingBuffers);
        pendingBuffers.clear();
      }
      pass->Execute(eManager);
    } else {
      pass->Record(eManager);
      gfx::CommandBufferId cmdId = pass->getCommandBufferId();
      if (cmdId.isValid()) {
        pendingBuffers.push_back(cmdId);
      }
    }
#ifndef NDEBUG
    if (m_profiler)
      m_profiler->endSection();
    ++passIdx;
#endif
  }

  // Submit any remaining recorded command buffers
  if (!pendingBuffers.empty()) {
    device.submit(pendingBuffers);
  }
}

void
FrameGraph::setViewport(u32 w, u32 h)
{
  m_width = w;
  m_height = h;
  for (const auto& pass : m_renderPass) {
    pass->setViewport(w, h);
  }
}
