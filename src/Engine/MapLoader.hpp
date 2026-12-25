#ifndef MAPLOADER_H_
#define MAPLOADER_H_

#include <Singleton.hpp>
#include <string>
#include <vector>

class ECSManager;

class MapLoader : public Singleton<MapLoader>
{
  friend class Singleton<MapLoader>;

public:
  // Load a map from a text file
  // X = wall, O = empty space
  // tileSize controls the scale of each tile
  void loadMap(const std::string& filename, float tileSize = 1.0f);

  // Parse a map file without creating any entities, for games that build the
  // level themselves from the tile queries below.
  void loadLayout(const std::string& filename, float tileSize = 1.0f);

  // Get dimensions of the loaded map
  int getWidth() const { return m_width; }
  int getHeight() const { return m_height; }
  float getTileSize() const { return m_tileSize; }

  // Raw tile character at grid (x, z); '\0' when out of range. Characters
  // other than 'X'/'x' are open floor, so maps can carry gameplay markers.
  char getTile(int x, int z) const
  {
    if (z < 0 || z >= static_cast<int>(m_mapData.size()) || x < 0 ||
        x >= static_cast<int>(m_mapData[z].size())) {
      return '\0';
    }
    return m_mapData[z][x];
  }

private:
  MapLoader() = default;
  ~MapLoader() = default;

  // Parse the map file and store the grid
  void parseMapFile(const std::string& filename);

  // Generate entities for walls and floor
  void generateMapEntities();

  // Create a wall cube at the specified position
  void createWall(int x, int z);

  // Create the floor plane
  void createFloor();

  ECSManager* m_ecsMan;
  std::vector<std::string> m_mapData;
  int m_width{ 0 };
  int m_height{ 0 };
  float m_tileSize{ 1.0f };
};

#endif // MAPLOADER_H_
