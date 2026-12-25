#ifndef GRAPHICSCOMPONENT_H_
#define GRAPHICSCOMPONENT_H_

#include "Objects/GraphicsObject.hpp"

struct GraphicsComponent
{
  explicit GraphicsComponent(std::shared_ptr<GraphicsObject> grapComp)
    : m_grapObj(std::move(grapComp))
  {
  }
  ~GraphicsComponent() = default;

  GraphicsComponent() = delete;

  std::shared_ptr<GraphicsObject> m_grapObj;
  // Drawn into point-light shadow maps. Those maps are cached and only
  // re-rendered when a light moves or this set changes, so only flag
  // geometry that never moves.
  bool staticShadowCaster{ false };

  enum class TYPE
  {
    POINT,
    LINE,
    QUAD,
    CUBE,
    MESH,
    HEIGHTMAP
  } type;
};
#endif // GRAPHICSCOMPONENT_H_
