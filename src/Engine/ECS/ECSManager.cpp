#include "ECSManager.hpp"
#ifndef NDEBUG
#include "Profiler.hpp"
#endif
#include "Components/GraphicsComponent.hpp"
#include "ECS/Components/AnimationComponent.hpp"
#include "ECS/Components/AudioSourceComponent.hpp"
#include "ECS/Components/CameraComponent.hpp"
#include "ECS/Components/LightingComponent.hpp"
#include "ECS/Components/ParticlesComponent.hpp"
#include "ECS/Components/PhysicsComponent.hpp"
#include "ECS/Components/PositionComponent.hpp"
#include "Graphics/RenderResources.hpp"
#include "Objects/GltfObject.hpp"
#include "ResourceManager.hpp"
#include "Systems/AnimationSystem.hpp"
#include "Systems/AudioSystem.hpp"
#include "Systems/CameraSystem.hpp"
#include "Systems/GraphicsSystem.hpp"
#include "Systems/ParticleSystem.hpp"
#include "Systems/PhysicsSystem.hpp"
#include "Systems/PositionSystem.hpp"
#include <algorithm>
#include <utility>

void
ECSManager::initializeSystems()
{
  m_systems["PHYSICS"] = &PhysicsSystem::getInstance();
  m_systems["POSITION"] = &PositionSystem::getInstance();
  m_systems["PARTICLES"] = &ParticleSystem::getInstance();
  m_systems["ANIMATION"] = &AnimationSystem::getInstance();
  m_systems["GRAPHICS"] = &GraphicsSystem::getInstance();
  m_systems["CAMERA"] = &CameraSystem::getInstance();
  m_systems["AUDIO"] = &AudioSystem::getInstance();

  // Explicit update order: camera -> particles -> animation -> audio ->
  // position -> graphics -> physics Audio runs after animation (needs camera
  // for listener) but before graphics. Physics runs last so that
  // forces/velocities set by the game layer (C# via C API) between frames are
  // consumed in the same frame's physics step.
  m_systemUpdateOrder = {
    m_systems["CAMERA"],  m_systems["PARTICLES"], m_systems["ANIMATION"],
    m_systems["AUDIO"],   m_systems["POSITION"],  m_systems["GRAPHICS"],
    m_systems["PHYSICS"],
  };

  for (auto* system : m_systemUpdateOrder) {
    system->initialize(*this);
  }
}

void
ECSManager::update(float dt)
{
#ifndef NDEBUG
  static constexpr std::string_view kSystemNames[] = { "Camera",    "Particles",
                                                       "Animation", "Audio",
                                                       "Position",  "Graphics",
                                                       "Physics" };
#endif

  for (size_t i = 0; i < m_systemUpdateOrder.size(); ++i) {
#ifndef NDEBUG
    // Skip timing Graphics — its internals are covered by render pass sections
    bool profileThis = m_profiler && kSystemNames[i] != "Graphics";
    if (profileThis)
      m_profiler->beginSection(kSystemNames[i], SectionCategory::kSystem);
#endif
    m_systemUpdateOrder[i]->update(dt);
#ifndef NDEBUG
    if (profileThis)
      m_profiler->endSection();
#endif
  }
}

Entity
ECSManager::createEntity(std::string name)
{
  Entity newEntity;

  // First try to reuse an available entity ID
  if (!m_availableEntityIds.empty()) {
    newEntity = m_availableEntityIds.front();
    m_availableEntityIds.pop();
  } else {
    // Check if we've hit the MAX_ENTITIES limit
    if (m_entityCount >= MAX_ENTITIES) {
      // Entity creation failed - return invalid entity ID
      return 0;
    }

    // Create new entity ID
    newEntity = (m_entityCount++);
  }

  m_entities.push_back(newEntity);
  m_entityNames[newEntity] = std::move(name);

  // Initialize the component mask for this entity
  m_entityComponentMasks[newEntity].reset();

  return newEntity;
}

std::shared_ptr<PointLight>
ECSManager::setupPointLight(Entity entity,
                            glm::vec3 color,
                            float constant,
                            float linear,
                            float quadratic,
                            glm::vec3 pos)
{
  auto pLight = std::make_shared<PointLight>();
  pLight->position = pos;
  pLight->color = color;
  pLight->constant = constant;
  pLight->linear = linear;
  pLight->quadratic = quadratic;
  emplaceComponent<LightingComponent>(
    entity, pLight, LightingComponent::TYPE::POINT);
  return pLight;
}

std::shared_ptr<DirectionalLight>
ECSManager::setupDirectionalLight(Entity entity,
                                  glm::vec3 color,
                                  float intensity,
                                  glm::vec3 dir)
{
  m_dirLightEntity = entity;
  auto dLight = std::make_shared<DirectionalLight>();
  dLight->direction = dir;
  dLight->color = color;
  dLight->intensity = intensity;
  emplaceComponent<LightingComponent>(
    m_dirLightEntity, dLight, LightingComponent::TYPE::DIRECTIONAL);
  return dLight;
}

void
ECSManager::updateDirLight(glm::vec3 color, float intensity, glm::vec3 dir)
{
  auto* lComp = getComponent<LightingComponent>(m_dirLightEntity);
  if (!lComp)
    return;
  auto* dLight = static_cast<DirectionalLight*>(lComp->light.get());
  dLight->direction = dir;
  dLight->color = color;
  dLight->intensity = intensity;
}

extern "C" void
SetMainCamera(int entity)
{
  CameraSystem::getInstance().setMainCamera(entity);
}

void
ECSManager::setViewport(u32 width, u32 height)
{
  auto cam = CameraSystem::getInstance().getMainCameraComponent();
  if (cam) {
    cam->m_width = width;
    cam->m_height = height;
    cam->m_matrixNeedsUpdate = true;
  }

  static_cast<GraphicsSystem*>(m_systems["GRAPHICS"])
    ->setViewport(width, height);
}

void
ECSManager::markStaticShadowChange(Entity entity)
{
  auto* gfx = getComponent<GraphicsComponent>(entity);
  auto* obj = gfx ? gfx->m_grapObj.get() : nullptr;
  if (!obj) {
    m_staticShadowChanges.push_back(kStaticShadowEverything);
    return;
  }

  auto* pos = getComponent<PositionComponent>(entity);
  glm::mat4 model = pos ? glm::translate(glm::mat4(1.0f), pos->position) *
                            glm::mat4_cast(pos->rotation) *
                            glm::scale(glm::mat4(1.0f), pos->scale)
                        : glm::identity<glm::mat4>();

  // World-space box around every primitive, from the model-space bounds.
  glm::vec3 lo(std::numeric_limits<float>::max());
  glm::vec3 hi(std::numeric_limits<float>::lowest());
  bool any = false;
  for (u32 nodeIdx = 0; nodeIdx < obj->p_numNodes; nodeIdx++) {
    if (obj->p_nodes[nodeIdx].mesh < 0) {
      continue;
    }
    glm::mat4 toWorld = model * obj->getMatrix(nodeIdx);
    Mesh& mesh = obj->p_meshes[obj->p_nodes[nodeIdx].mesh];
    for (u32 primIdx = 0; primIdx < mesh.numPrims; primIdx++) {
      const Primitive& prim = mesh.m_primitives[primIdx];
      if (!prim.m_hasBounds) {
        m_staticShadowChanges.push_back(kStaticShadowEverything);
        return;
      }
      for (int corner = 0; corner < 8; corner++) {
        glm::vec3 local((corner & 1) ? prim.m_boundsMax.x : prim.m_boundsMin.x,
                        (corner & 2) ? prim.m_boundsMax.y : prim.m_boundsMin.y,
                        (corner & 4) ? prim.m_boundsMax.z : prim.m_boundsMin.z);
        glm::vec3 world = glm::vec3(toWorld * glm::vec4(local, 1.0f));
        lo = glm::min(lo, world);
        hi = glm::max(hi, world);
        any = true;
      }
    }
  }
  if (any) {
    m_staticShadowChanges.emplace_back((lo + hi) * 0.5f,
                                       glm::length(hi - lo) * 0.5f);
  }
}

void
ECSManager::markIfStaticShadowCaster(Entity entity)
{
  if (auto* gfx = getComponent<GraphicsComponent>(entity);
      gfx && gfx->staticShadowCaster) {
    markStaticShadowChange(entity);
  }
}

void
ECSManager::reset()
{
  // Clear all entities
  m_entities.clear();
  m_entityNames.clear();

  // Reset all component pools
  for (auto& pool : m_componentPools) {
    if (pool) {
      pool->clear();
    }
  }

  // Reset all component masks
  for (auto& mask : m_entityComponentMasks) {
    mask.reset();
  }

  // Reset entity counter
  m_entityCount = 1;

  // Every static shadow caster is gone: cached point shadow maps are stale.
  m_staticShadowChanges.assign(1, kStaticShadowEverything);

  // Clear entity ID reuse queue
  while (!m_availableEntityIds.empty()) {
    m_availableEntityIds.pop();
  }
}

void
ECSManager::destroyEntity(Entity entity)
{
  // Validate entity exists
  if (entity == 0 || entity >= MAX_ENTITIES) {
    return; // Invalid entity ID
  }

  // Check if entity actually exists in our active list
  auto entityIt = std::ranges::find(m_entities, entity);
  if (entityIt == m_entities.end()) {
    return; // Entity doesn't exist
  }

  if (auto* gfx = getComponent<GraphicsComponent>(entity);
      gfx && gfx->staticShadowCaster) {
    markStaticShadowChange(entity);
  }

  // Remove the entity from the active entities list
  m_entities.erase(entityIt);

  // Clear all components for this entity
  m_entityComponentMasks[entity].reset();

  // Notify all component pools that the entity was destroyed
  for (auto& pool : m_componentPools) {
    if (pool) {
      pool->entityDestroyed(entity);
    }
  }

  // Remove the entity name
  m_entityNames.erase(entity);

  // Add the entity ID back to the reuse pool
  m_availableEntityIds.push(entity);
}

// Api stuff
extern "C"
{
  bool EntityOnGround(unsigned int entity)
  {
    return PhysicsSystem::getInstance().entityOnGround(entity);
  }

  void SetRotation(unsigned int entity, float angle)
  {
    auto& ecs = ECSManager::getInstance();
    auto p = ecs.getComponent<PositionComponent>(entity);
    if (!p)
      return;
    ecs.markIfStaticShadowCaster(entity); // Where it was...
    p->rotation = glm::eulerAngleY(angle);
    ecs.markIfStaticShadowCaster(entity); // ...and where it is now.
  }

  void SetVelocity(unsigned int entity, float x, float y, float z)
  {
    auto phy = ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().setLinearVelocity(phy->getBodyID(), x, y, z);
    }
  }

  void SetHorizontalVelocity(unsigned int entity, float x, float z)
  {
    auto phy = ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().setHorizontalVelocity(
        phy->getBodyID(), x, z);
    }
  }

  void GetVelocity(unsigned int entity, float* velocity)
  {
    velocity[0] = 0.0f;
    velocity[1] = 0.0f;
    velocity[2] = 0.0f;
    auto phy = ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().getLinearVelocity(phy->getBodyID(),
                                                     velocity);
    }
  }

  void AddImpulse(unsigned int entity, float x, float y, float z)
  {
    auto phy = ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().addImpulse(phy->getBodyID(), x, y, z);
    }
  }

  void AddForce(unsigned int entity, float x, float y, float z)
  {
    auto phy = ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().addForce(phy->getBodyID(), x, y, z);
    }
  }

  void AddGraphicsComponent(int entity, const char* model)
  {
    if (!model) {
      std::cerr << "AddGraphicsComponent: null model\n";
      return;
    }
    const std::string path = std::string("resources/Models/") + model;

    std::shared_ptr<GltfObject> obj =
      ResourceManager::getInstance().getGltfModel(path);

    const bool hasAnims = obj->p_numAnimations > 0;

    auto& ecs = ECSManager::getInstance();
    // Replacing a static caster's model clears its flag: its old shape must
    // leave the cached shadow maps.
    ecs.markIfStaticShadowCaster(entity);
    ecs.emplaceComponent<GraphicsComponent>(entity, std::move(obj));
    if (hasAnims) {
      ecs.emplaceComponent<AnimationComponent>(entity);
    }
  }

  void AddPositionComponent(int entity,
                            float pos[3],
                            float scale[3],
                            float rot[3])
  {
    auto& posComp =
      ECSManager::getInstance().emplaceComponent<PositionComponent>(entity);
    posComp.position = glm::vec3(pos[0], pos[1], pos[2]);
    posComp.scale = glm::vec3(scale[0], scale[1], scale[2]);
    posComp.rotation =
      glm::vec3(rot[0], rot[1], rot[2]); // TODO is this correct?
  }

  void AddPhysicsComponent(int entity, float mass, int type)
  {
    ECSManager::getInstance().emplaceComponent<PhysicsComponent>(
      entity, entity, mass, CollisionShapeType(type));
  }

  void AddCameraComponent(int entity, bool main, float offset[3])
  {
    auto& cam = ECSManager::getInstance().emplaceComponent<CameraComponent>(
      entity, glm::vec3(offset[0], offset[1], offset[2]));
    CameraSystem::tilt(&cam, -30.0f);
    if (main) {
      CameraSystem::getInstance().setMainCamera(entity);
    }
  }

  void SetCameraOrientation(int entity,
                            float frontX,
                            float frontY,
                            float frontZ,
                            float upX,
                            float upY,
                            float upZ)
  {
    auto* cam = ECSManager::getInstance().getComponent<CameraComponent>(entity);
    if (cam) {
      cam->m_front = glm::vec3(frontX, frontY, frontZ);
      cam->m_up = glm::vec3(upX, upY, upZ);
      cam->m_matrixNeedsUpdate = true;
    }
  }

  int CreateEntity(const char* name)
  {
    return ECSManager::getInstance().createEntity(name);
  }

  void PauseAnimation(unsigned int entity)
  {
    auto a = ECSManager::getInstance().getComponent<AnimationComponent>(entity);
    if (!a)
      return;
    a->isPlaying = false;
  }

  void StartAnimation(unsigned int entity)
  {
    auto a = ECSManager::getInstance().getComponent<AnimationComponent>(entity);
    if (!a)
      return;
    a->isPlaying = true;
  }

  void SetAnimationIndex(unsigned int entity, unsigned int idx)
  {
    auto a = ECSManager::getInstance().getComponent<AnimationComponent>(entity);
    if (!a)
      return;
    if (a->animationIndex != idx || a->blending) {
      a->animationIndex = idx;
      a->currentTime = 0;
      a->blending = false;
    }
  }

  void CrossfadeAnimation(unsigned int entity,
                          unsigned int targetIndex,
                          float duration)
  {
    auto a = ECSManager::getInstance().getComponent<AnimationComponent>(entity);
    if (!a)
      return;

    // Already playing or blending to this target — nothing to do
    if (a->animationIndex == targetIndex)
      return;

    // Zero/negative duration — hard cut
    if (duration <= 0.0f) {
      a->animationIndex = targetIndex;
      a->currentTime = 0.0f;
      a->blending = false;
      return;
    }

    a->blendFromIndex = a->animationIndex;
    a->blendFromTime = a->currentTime;
    a->animationIndex = targetIndex;
    a->currentTime = 0.0f;
    a->blending = true;
    a->blendWeight = 0.0f;
    a->blendDuration = duration;
    a->blendElapsed = 0.0f;
  }

  bool GetSimulatePhysics()
  {
    return ECSManager::getInstance().getSimulatePhysics();
  }

  // Audio API
  void AddAudioSourceComponent(int entity, const char* clipPath)
  {
    ECSManager::getInstance().emplaceComponent<AudioSourceComponent>(
      entity, std::string(clipPath));
  }

  void Audio_Play(unsigned int entity)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio) {
      audio->play = true;
      audio->stop = false;
    }
  }

  void Audio_Stop(unsigned int entity)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio) {
      audio->stop = true;
      audio->play = false;
    }
  }

  void Audio_SetVolume(unsigned int entity, float volume)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->volume = volume;
  }

  void Audio_SetPitch(unsigned int entity, float pitch)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->pitch = pitch;
  }

  void Audio_SetLoop(unsigned int entity, bool loop)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->loop = loop;
  }

  void Audio_Set3D(unsigned int entity, bool is3D)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->is3D = is3D;
  }

  void Audio_SetMinDistance(unsigned int entity, float dist)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->minDistance = dist;
  }

  void Audio_SetMaxDistance(unsigned int entity, float dist)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    if (audio)
      audio->maxDistance = dist;
  }

  bool Audio_IsPlaying(unsigned int entity)
  {
    auto* audio =
      ECSManager::getInstance().getComponent<AudioSourceComponent>(entity);
    return audio ? audio->isPlaying : false;
  }

  void Audio_SetMasterVolume(float volume)
  {
    AudioSystem::getInstance().setMasterVolume(volume);
  }

  float Audio_GetMasterVolume()
  {
    return AudioSystem::getInstance().getMasterVolume();
  }

  void Audio_LoadClip(const char* path)
  {
    AudioSystem::getInstance().loadAudioClip(path);
  }

  // Entity Management API
  void DestroyEntity(unsigned int entity)
  {
    ECSManager::getInstance().destroyEntity(entity);
  }

  int GetEntityCount()
  {
    return static_cast<int>(ECSManager::getInstance().getEntities().size());
  }

  unsigned int GetEntityAtIndex(int index)
  {
    const auto& entities = ECSManager::getInstance().getEntities();
    if (index < 0 || index >= static_cast<int>(entities.size()))
      return 0;
    return static_cast<unsigned int>(entities[index]);
  }

  bool HasComponent(unsigned int entity, int componentType)
  {
    auto& ecs = ECSManager::getInstance();
    switch (componentType) {
      case 0:
        return ecs.hasComponent<PositionComponent>(entity);
      case 1:
        return ecs.hasComponent<PhysicsComponent>(entity);
      case 2:
        return ecs.hasComponent<GraphicsComponent>(entity);
      case 3:
        return ecs.hasComponent<CameraComponent>(entity);
      case 4:
        return ecs.hasComponent<AnimationComponent>(entity);
      case 5:
        return ecs.hasComponent<LightingComponent>(entity);
      case 6:
        return ecs.hasComponent<ParticlesComponent>(entity);
      case 7:
        return ecs.hasComponent<AudioSourceComponent>(entity);
      default:
        return false;
    }
  }

  // Transform API
  void GetPosition(unsigned int entity, float* outX, float* outY, float* outZ)
  {
    auto* p = ECSManager::getInstance().getComponent<PositionComponent>(entity);
    if (!p) {
      *outX = *outY = *outZ = 0.0f;
      return;
    }
    *outX = p->position.x;
    *outY = p->position.y;
    *outZ = p->position.z;
  }

  void SetPosition(unsigned int entity, float x, float y, float z)
  {
    auto& ecs = ECSManager::getInstance();
    auto* p = ecs.getComponent<PositionComponent>(entity);
    if (p) {
      ecs.markIfStaticShadowCaster(entity);
      p->position = glm::vec3(x, y, z);
      ecs.markIfStaticShadowCaster(entity);
    }
  }

  void GetScale(unsigned int entity, float* outX, float* outY, float* outZ)
  {
    auto* p = ECSManager::getInstance().getComponent<PositionComponent>(entity);
    if (!p) {
      *outX = *outY = *outZ = 0.0f;
      return;
    }
    *outX = p->scale.x;
    *outY = p->scale.y;
    *outZ = p->scale.z;
  }

  void SetScale(unsigned int entity, float x, float y, float z)
  {
    auto& ecs = ECSManager::getInstance();
    auto* p = ecs.getComponent<PositionComponent>(entity);
    if (p) {
      ecs.markIfStaticShadowCaster(entity);
      p->scale = glm::vec3(x, y, z);
      ecs.markIfStaticShadowCaster(entity);
    }
  }

  void GetRotationQuat(unsigned int entity,
                       float* outX,
                       float* outY,
                       float* outZ,
                       float* outW)
  {
    auto* p = ECSManager::getInstance().getComponent<PositionComponent>(entity);
    if (!p) {
      *outX = *outY = *outZ = *outW = 0.0f;
      return;
    }
    *outX = p->rotation.x;
    *outY = p->rotation.y;
    *outZ = p->rotation.z;
    *outW = p->rotation.w;
  }

  void SetRotationQuat(unsigned int entity, float x, float y, float z, float w)
  {
    auto& ecs = ECSManager::getInstance();
    auto* p = ecs.getComponent<PositionComponent>(entity);
    if (p) {
      ecs.markIfStaticShadowCaster(entity);
      p->rotation = glm::quat(w, x, y, z);
      ecs.markIfStaticShadowCaster(entity);
    }
  }

  // Camera API
  void SetCameraFov(unsigned int entity, float fov)
  {
    auto* cam = ECSManager::getInstance().getComponent<CameraComponent>(entity);
    if (cam) {
      cam->m_fov = fov;
      cam->m_matrixNeedsUpdate = true;
    }
  }

  void SetCameraFarPlane(unsigned int entity, float farPlane)
  {
    auto* cam = ECSManager::getInstance().getComponent<CameraComponent>(entity);
    if (cam) {
      cam->m_far = farPlane;
      cam->m_matrixNeedsUpdate = true;
    }
  }

  void SetCameraNearPlane(unsigned int entity, float nearPlane)
  {
    auto* cam = ECSManager::getInstance().getComponent<CameraComponent>(entity);
    if (cam) {
      cam->m_near = nearPlane;
      cam->m_matrixNeedsUpdate = true;
    }
  }

  void GetCameraPosition(unsigned int entity,
                         float* outX,
                         float* outY,
                         float* outZ)
  {
    auto* cam = ECSManager::getInstance().getComponent<CameraComponent>(entity);
    if (!cam) {
      *outX = *outY = *outZ = 0.0f;
      return;
    }
    *outX = cam->m_position.x;
    *outY = cam->m_position.y;
    *outZ = cam->m_position.z;
  }

  // Physics API
  void SetGravity(float x, float y, float z)
  {
    PhysicsSystem::getInstance().setGravity(x, y, z);
  }

  void OptimizePhysicsBroadPhase()
  {
    PhysicsSystem::getInstance().optimizeBroadPhase();
  }

  void SetSimulatePhysics(bool simulate)
  {
    ECSManager::getInstance().setSimulatePhysics(simulate);
  }

  void SetPhysicsTransform(unsigned int entity,
                           float posX,
                           float posY,
                           float posZ,
                           float rotX,
                           float rotY,
                           float rotZ,
                           float rotW)
  {
    auto* phy =
      ECSManager::getInstance().getComponent<PhysicsComponent>(entity);
    if (phy && phy->isValid()) {
      PhysicsSystem::getInstance().setTransform(
        phy->getBodyID(), posX, posY, posZ, rotX, rotY, rotZ, rotW);
    }
  }

  // Lighting API
  void AddPointLight(unsigned int entity,
                     float r,
                     float g,
                     float b,
                     float constant,
                     float linear,
                     float quadratic,
                     float x,
                     float y,
                     float z)
  {
    ECSManager::getInstance().setupPointLight(entity,
                                              glm::vec3(r, g, b),
                                              constant,
                                              linear,
                                              quadratic,
                                              glm::vec3(x, y, z));
  }

  void AddDirectionalLight(unsigned int entity,
                           float r,
                           float g,
                           float b,
                           float intensity,
                           float dirX,
                           float dirY,
                           float dirZ)
  {
    ECSManager::getInstance().setupDirectionalLight(
      entity, glm::vec3(r, g, b), intensity, glm::vec3(dirX, dirY, dirZ));
  }

  void UpdateDirectionalLight(float r,
                              float g,
                              float b,
                              float intensity,
                              float dirX,
                              float dirY,
                              float dirZ)
  {
    ECSManager::getInstance().updateDirLight(
      glm::vec3(r, g, b), intensity, glm::vec3(dirX, dirY, dirZ));
  }

  void SetPointLightColor(unsigned int entity, float r, float g, float b)
  {
    auto* lComp =
      ECSManager::getInstance().getComponent<LightingComponent>(entity);
    if (lComp && lComp->type == LightingComponent::TYPE::POINT) {
      auto* pLight = static_cast<PointLight*>(lComp->light.get());
      pLight->color = glm::vec3(r, g, b);
    }
  }

  void SetPointLightPosition(unsigned int entity, float x, float y, float z)
  {
    auto* lComp =
      ECSManager::getInstance().getComponent<LightingComponent>(entity);
    if (lComp && lComp->type == LightingComponent::TYPE::POINT) {
      auto* pLight = static_cast<PointLight*>(lComp->light.get());
      pLight->position = glm::vec3(x, y, z);
    }
  }

  void SetPointLightRadius(unsigned int entity, float radius)
  {
    auto* lComp =
      ECSManager::getInstance().getComponent<LightingComponent>(entity);
    if (lComp && lComp->type == LightingComponent::TYPE::POINT) {
      static_cast<PointLight*>(lComp->light.get())->radius = radius;
    }
  }

  void SetPointLightShadows(unsigned int entity, bool enabled)
  {
    auto* lComp =
      ECSManager::getInstance().getComponent<LightingComponent>(entity);
    if (lComp && lComp->type == LightingComponent::TYPE::POINT) {
      static_cast<PointLight*>(lComp->light.get())->castShadows = enabled;
    }
  }

  void SetStaticShadowCaster(unsigned int entity, bool enabled)
  {
    auto& ecs = ECSManager::getInstance();
    auto* gfx = ecs.getComponent<GraphicsComponent>(entity);
    if (gfx && gfx->staticShadowCaster != enabled) {
      gfx->staticShadowCaster = enabled;
      ecs.markStaticShadowChange(entity);
    }
  }

  void SetExposure(float exposure)
  {
    gfx::RenderResources::getInstance().setExposure(exposure);
  }

  void SetAmbientIntensity(float intensity)
  {
    gfx::RenderResources::getInstance().setAmbientIntensity(intensity);
  }

  // Particles API
  void AddParticlesComponent(unsigned int entity,
                             float velX,
                             float velY,
                             float velZ)
  {
    ECSManager::getInstance().emplaceComponent<ParticlesComponent>(
      entity, glm::vec3(velX, velY, velZ));
  }

  void SetParticleVelocity(unsigned int entity, float x, float y, float z)
  {
    auto* pc =
      ECSManager::getInstance().getComponent<ParticlesComponent>(entity);
    if (pc)
      pc->velocity = glm::vec3(x, y, z);
  }

  void SetParticleRate(unsigned int entity, unsigned int rate)
  {
    auto* pc =
      ECSManager::getInstance().getComponent<ParticlesComponent>(entity);
    if (pc)
      pc->numNewParticles = rate;
  }

  // ECS Reset
  void ResetECS()
  {
    ECSManager::getInstance().reset();
  }
};
