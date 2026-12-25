using System;
using System.Collections.Generic;
using System.Numerics;
using Hastur.Bindings;

namespace World
{
    /// <summary>
    /// Builds the enclosed arena from a grid map and answers the game's
    /// questions about it: which tiles are solid and where a shot stops.
    ///
    /// Map legend: X (or x) wall, o pillar (both floor to ceiling), c crate,
    /// b barrier (low cover); P player start; anything else is open floor.
    /// Models are in resources/Models/gltf/target_deck/.
    /// </summary>
    public sealed class Level
    {
        public const float TileSize = 2.0f;
        // The engine's static ground body has its top surface at y = 0.
        public const float FloorY = 0.0f;
        public const float CeilingY = 4.0f;

        /// <summary>Folder (under resources/Models) of the level, drone and blaster models.</summary>
        public const string ModelDir = "gltf/target_deck/";
        // Tiles between ceiling lamps. Every lamp is a shadowed point light: the
        // engine shadows at most LightingUtil::kMaxShadowedPointLights (24) and
        // lights at most gfx::kMaxPointLights (48) in view, so a bigger map or
        // a tighter grid needs those raised. 30x21 tiles at 5 gives 24 lamps.
        private const int LampSpacing = 5;
        private const float LampRadius = 12.0f;
        private const float RayStep = 0.05f;
        private const float SurfaceTileSize = 16.0f; // floor_tile.glb / ceiling_tile.glb side, in metres.
        // Pillar shape (pillar.glb scaled 2 x 4 x 2):
        // a round shaft (light rings included) flaring to a wider base and
        // cap. Shots test this, not the whole tile.
        private const float PillarRadius = 0.57f;
        private const float PillarCapRadius = 0.72f;
        private const float PillarCapHeight = 0.32f;
        private const float PillarColliderWidth = 1.2f; // Physics box around the shaft.

        private readonly bool[] wall;
        private readonly float[] blockHeight;
        private readonly bool[] pillar;
        private bool entityLimitReported;

        public int Width { get; }
        public int Height { get; }
        public (int x, int z) PlayerStart { get; } = (1, 1);
        public List<(int x, int z)> OpenTiles { get; } = new List<(int x, int z)>();

        public Level(string mapPath)
        {
            EngineApi.LoadMapLayout(mapPath, TileSize);
            Width = EngineApi.Map_GetWidth();
            Height = EngineApi.Map_GetHeight();
            wall = new bool[Width * Height];
            blockHeight = new float[Width * Height];
            pillar = new bool[Width * Height];

            for (int z = 0; z < Height; z++)
            {
                for (int x = 0; x < Width; x++)
                {
                    char tile = (char)EngineApi.Map_GetTile(x, z);
                    switch (tile)
                    {
                        case 'X':
                        case 'x': AddBlock(x, z, "wall.glb", CeilingY); break;
                        case 'o':
                            AddBlock(x, z, "pillar.glb", CeilingY, PillarColliderWidth);
                            pillar[Index(x, z)] = true;
                            break;
                        case 'c': AddBlock(x, z, "crate.glb", 1.7f); break;
                        case 'b': AddBlock(x, z, "barrier.glb", 1.1f); break;
                        // Short rows read as '\0'; treat the gap as solid.
                        case '\0': wall[Index(x, z)] = true; blockHeight[Index(x, z)] = CeilingY; break;
                        case 'P': PlayerStart = (x, z); OpenTiles.Add((x, z)); break;
                        default: OpenTiles.Add((x, z)); break;
                    }
                }
            }
            EngineApi.OptimizePhysicsBroadPhase();
            if (OpenTiles.Count == 0)
            {
                Console.Error.WriteLine($"Level: '{mapPath}' is missing or has no open floor; nothing to play on.");
            }

            LaySurfaces();
            HangLamps();
        }

        /// <summary>
        /// A solid tile. Block models fill the unit cube, so scaling one to
        /// (tile, height, tile) matches the engine's box collider exactly.
        /// A slimmer model (a pillar) passes a narrower colliderWidth instead.
        /// </summary>
        private void AddBlock(int x, int z, string model, float height, float colliderWidth = TileSize)
        {
            wall[Index(x, z)] = true;
            blockHeight[Index(x, z)] = height;
            Vector3 center = TileCenter(x, z);

            int entity = EngineApi.CreateEntity("Block");
            if (entity == 0)
            {
                // 0 means the engine's entity limit is reached: the rest of
                // the map can't be built. The tile still blocks movement.
                if (!entityLimitReported)
                {
                    Console.Error.WriteLine($"Level: entity limit reached at tile ({x}, {z}); map is too large.");
                    entityLimitReported = true;
                }
                return;
            }
            EngineApi.AddPositionComponent(entity,
                new float[] { center.X, FloorY + height / 2.0f, center.Z },
                new float[] { TileSize, height, TileSize },
                new float[] { 0, 0, 0 });
            EngineApi.AddGraphicsComponent(entity, ModelDir + model);
            EngineApi.SetStaticShadowCaster(entity, true);  // Blocks the ceiling lamps' light.

            // The engine sizes a box collider from the entity's scale, so a
            // narrower one needs its own (invisible) entity.
            int collider = entity;
            if (colliderWidth < TileSize)
            {
                collider = EngineApi.CreateEntity("BlockCollider");
                if (collider == 0)
                {
                    return;
                }
                EngineApi.AddPositionComponent(collider,
                    new float[] { center.X, FloorY + height / 2.0f, center.Z },
                    new float[] { colliderWidth, height, colliderWidth },
                    new float[] { 0, 0, 0 });
            }
            EngineApi.AddPhysicsComponent(collider, 0.0f, 0); // mass 0 = static, 0 = box
        }

        private static int AddScenery(string model, Vector3 position)
        {
            int entity = EngineApi.CreateEntity("Scenery");
            EngineApi.AddPositionComponent(entity,
                new float[] { position.X, position.Y, position.Z },
                new float[] { 1, 1, 1 },
                new float[] { 0, 0, 0 });
            EngineApi.AddGraphicsComponent(entity, ModelDir + model);
            return entity;
        }

        /// <summary>
        /// Covers the map with floor and ceiling tiles, starting at its corner
        /// so the deck plating lines up with the map grid. Tiles may overhang
        /// the outer walls; nothing outside them is visible.
        /// </summary>
        private void LaySurfaces()
        {
            float left = -Width * TileSize / 2.0f;
            float top = -Height * TileSize / 2.0f;
            int across = (int)MathF.Ceiling(Width * TileSize / SurfaceTileSize);
            int down = (int)MathF.Ceiling(Height * TileSize / SurfaceTileSize);
            for (int i = 0; i < across; i++)
            {
                for (int j = 0; j < down; j++)
                {
                    float x = left + (i + 0.5f) * SurfaceTileSize;
                    float z = top + (j + 0.5f) * SurfaceTileSize;
                    AddScenery("floor_tile.glb", new Vector3(x, FloorY, z));
                    AddScenery("ceiling_tile.glb", new Vector3(x, CeilingY, z));
                }
            }
        }

        /// <summary>
        /// A grid of ceiling lamps, each a fixture plus a point light. Every
        /// third one is warm.
        /// </summary>
        private void HangLamps()
        {
            int count = 0;
            for (int z = 2; z < Height - 1; z += LampSpacing)
            {
                for (int x = 2; x < Width - 1; x += LampSpacing)
                {
                    // Shift off anything that reaches the ceiling.
                    (int x, int z) spot = (x, z);
                    foreach (var (dx, dz) in new[] { (0, 0), (1, 0), (0, 1), (-1, 0), (0, -1) })
                    {
                        spot = (x + dx, z + dz);
                        if (BlockHeightAt(spot.x, spot.z) < CeilingY)
                        {
                            break;
                        }
                    }
                    if (BlockHeightAt(spot.x, spot.z) >= CeilingY)
                    {
                        continue;
                    }

                    bool warm = count++ % 3 == 2;
                    Vector3 at = TileCenter(spot.x, spot.z);
                    int lamp = AddScenery(warm ? "lamp_warm.glb" : "lamp.glb", new Vector3(at.X, CeilingY, at.Z));
                    if (warm)
                    {
                        EngineApi.AddPointLight(lamp, 52.0f, 26.0f, 7.5f, 1.0f, 0.0f, 3.0f, at.X, CeilingY - 0.5f, at.Z);
                    }
                    else
                    {
                        EngineApi.AddPointLight(lamp, 34.0f, 38.0f, 45.0f, 1.0f, 0.0f, 3.0f, at.X, CeilingY - 0.5f, at.Z);
                    }
                    EngineApi.SetPointLightRadius(lamp, LampRadius);
                    // Lamps never move, so their shadow maps are rendered once.
                    EngineApi.SetPointLightShadows(lamp, true);
                }
            }
        }

        private float BlockHeightAt(int x, int z) =>
            x < 0 || z < 0 || x >= Width || z >= Height ? CeilingY : blockHeight[Index(x, z)];

        /// <summary>
        /// Distance along a ray to the first wall, block, floor or ceiling, or
        /// maxDistance if it reaches that far unobstructed.
        /// </summary>
        public float RayToSolid(Vector3 origin, Vector3 direction, float maxDistance)
        {
            for (float d = 0.0f; d < maxDistance; d += RayStep)
            {
                Vector3 p = origin + direction * d;
                if (p.Y <= FloorY || p.Y >= CeilingY || IsSolidAt(p))
                {
                    return d;
                }
            }
            return maxDistance;
        }

        /// <summary>Whether a point is inside a block, using each block's real shape.</summary>
        private bool IsSolidAt(Vector3 p)
        {
            int x = (int)MathF.Floor(p.X / TileSize + Width / 2.0f);
            int z = (int)MathF.Floor(p.Z / TileSize + Height / 2.0f);
            if (p.Y >= BlockHeightAt(x, z))
            {
                return false;
            }
            if (x < 0 || z < 0 || x >= Width || z >= Height || !pillar[Index(x, z)])
            {
                return true; // Walls, crates and barriers fill their tile.
            }

            Vector3 centre = TileCenter(x, z);
            float dx = p.X - centre.X;
            float dz = p.Z - centre.Z;
            bool inCap = p.Y < FloorY + PillarCapHeight || p.Y > CeilingY - PillarCapHeight;
            float radius = inCap ? PillarCapRadius : PillarRadius;
            return dx * dx + dz * dz < radius * radius;
        }

        public bool HasLineOfSight(Vector3 from, Vector3 to)
        {
            Vector3 delta = to - from;
            float distance = delta.Length();
            return distance < 0.001f || RayToSolid(from, delta / distance, distance) >= distance;
        }

        public bool IsWall(int x, int z) =>
            x < 0 || z < 0 || x >= Width || z >= Height || wall[Index(x, z)];

        /// <summary>Height of the solid block under a world position; 0 over open floor, ceiling height outside the map.</summary>
        public float BlockHeightAt(Vector3 position)
        {
            int x = (int)MathF.Floor(position.X / TileSize + Width / 2.0f);
            int z = (int)MathF.Floor(position.Z / TileSize + Height / 2.0f);
            return BlockHeightAt(x, z);
        }

        public Vector3 TileCenter(int x, int z) => new Vector3(
            (x + 0.5f - Width / 2.0f) * TileSize,
            FloorY,
            (z + 0.5f - Height / 2.0f) * TileSize);

        private int Index(int x, int z) => z * Width + x;
    }
}
