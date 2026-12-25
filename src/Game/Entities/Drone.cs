using System;
using System.Numerics;
using Hastur.Bindings;
using World;

namespace Entities
{
    /// <summary>
    /// A hovering target. Drones drift from tile to tile around the deck. One
    /// that sees the player nearby is "alerted": it glows hotter and bolts
    /// for whichever neighbouring tile is farthest away. Once only a few are
    /// left they close in on the player instead.
    /// </summary>
    public sealed class Drone
    {
        public const float HitRadius = 0.52f;

        private const float SpawnSeconds = 0.3f;
        private const float DriftSpeed = 1.8f;
        private const float FleeSpeed = 4.6f;
        private const float SeekSpeed = 3.0f;
        private const float Steering = 5.0f;        // How quickly velocity follows the wanted direction.
        private const float AlertDistance = 13.0f;
        private const float AlertSeconds = 1.5f;    // Stays alerted this long after losing sight.
        private const float BodyClearance = 0.7f;   // Must clear a block by this much to fly over it.
        private static readonly (int dx, int dz)[] Steps = { (1, 0), (-1, 0), (0, 1), (0, -1) };

        private readonly int entityId;
        private readonly float height;
        private readonly float phase;
        private readonly Random random;
        private (int x, int z) tile;       // Tile being headed for.
        private (int x, int z) cameFrom;
        private Vector3 velocity;
        private Vector3 centre;            // Position without the hover bob.
        private float age;
        private float pause;
        private float alert;
        private bool glowingHot;

        public Vector3 Position { get; private set; }

        public Drone((int x, int z) tile, float height, Level level, Random random)
        {
            this.tile = tile;
            this.height = height;
            this.random = random;
            cameFrom = tile;
            phase = (float)(random.NextDouble() * Math.PI * 2.0);
            pause = (float)random.NextDouble() * 2.0f;
            centre = level.TileCenter(tile.x, tile.z) + new Vector3(0, height, 0);
            Position = centre;

            entityId = EngineApi.CreateEntity("Drone");
            EngineApi.AddPositionComponent(entityId,
                new float[] { centre.X, centre.Y, centre.Z },
                new float[] { 0.01f, 0.01f, 0.01f },
                new float[] { 0, 0, 0 });
            EngineApi.AddGraphicsComponent(entityId, Level.ModelDir + "drone.glb");
            EngineApi.AddPointLight(entityId, 6.0f, 0.7f, 0.3f, 1.0f, 0.0f, 4.0f, centre.X, centre.Y, centre.Z);
            // Moving lights get no shadow map, so keep the glow local or it shows through walls.
            EngineApi.SetPointLightRadius(entityId, 3.0f);
        }

        /// <param name="seek">True when this is one of the last drones: approach the player rather than flee.</param>
        public void Update(float dt, Level level, Vector3 playerEye, bool seek)
        {
            age += dt;

            bool seesPlayer = Vector3.Distance(centre, playerEye) < AlertDistance
                && level.HasLineOfSight(centre, playerEye);
            alert = seesPlayer ? AlertSeconds : MathF.Max(alert - dt, 0.0f);
            bool alerted = alert > 0.0f;
            if (alerted != glowingHot)
            {
                glowingHot = alerted;
                if (alerted)
                {
                    EngineApi.SetPointLightColor(entityId, 16.0f, 3.0f, 0.6f);
                }
                else
                {
                    EngineApi.SetPointLightColor(entityId, 6.0f, 0.7f, 0.3f);
                }
            }

            Vector3 goal = level.TileCenter(tile.x, tile.z) + new Vector3(0, height, 0);
            Vector3 toGoal = goal - centre;
            if (toGoal.Length() < 0.35f)
            {
                // Arrived. Drifting drones hang about for a moment; alerted ones keep moving.
                pause -= dt;
                if (alerted || seek || pause <= 0.0f)
                {
                    ChooseNextTile(level, playerEye, alerted && !seek, seek);
                    pause = 0.4f + (float)random.NextDouble() * 1.8f;
                }
            }

            float speed = seek ? SeekSpeed : alerted ? FleeSpeed : DriftSpeed;
            Vector3 wanted = toGoal.Length() > 0.05f ? Vector3.Normalize(toGoal) * MathF.Min(speed, toGoal.Length() * 4.0f) : Vector3.Zero;
            velocity += (wanted - velocity) * MathF.Min(Steering * dt, 1.0f);
            centre += velocity * dt;

            Vector3 p = centre;
            p.Y += MathF.Sin(age * 2.0f + phase) * 0.12f;
            Position = p;

            // Grow in after spawning.
            float grow = MathF.Min(age / SpawnSeconds, 1.0f);
            float scale = grow * (2.0f - grow);
            EngineApi.SetScale(entityId, scale, scale, scale);
            EngineApi.SetPosition(entityId, p.X, p.Y, p.Z);
            EngineApi.SetRotation(entityId, age * (alerted ? 6.0f : 1.8f) + phase);
            EngineApi.SetPointLightPosition(entityId, p.X, p.Y, p.Z);
        }

        private void ChooseNextTile(Level level, Vector3 player, bool flee, bool seek)
        {
            var best = tile;
            float bestScore = float.MinValue;
            foreach (var (dx, dz) in Steps)
            {
                var next = (x: tile.x + dx, z: tile.z + dz);
                Vector3 at = level.TileCenter(next.x, next.z);
                if (level.BlockHeightAt(at) > height - BodyClearance)
                {
                    continue; // Solid at this drone's altitude.
                }
                float distance = Vector3.Distance(at, new Vector3(player.X, 0, player.Z));
                // Random jitter keeps the choice from being predictable; doubling back is discouraged.
                float score = (float)random.NextDouble() * (flee || seek ? 1.5f : 10.0f)
                    + (flee ? distance : seek ? -distance : 0.0f)
                    - (next == cameFrom ? (flee ? 1.0f : 6.0f) : 0.0f);
                if (score > bestScore)
                {
                    bestScore = score;
                    best = next;
                }
            }
            // A seeking drone holds off rather than flying into the player's face.
            if (seek && Vector3.Distance(centre, player) < 6.0f)
            {
                return;
            }
            cameFrom = tile;
            tile = best;
        }

        /// <summary>Distance along a ray to this drone, or false if the ray misses.</summary>
        public bool RayHit(Vector3 origin, Vector3 direction, out float distance)
        {
            Vector3 toCentre = Position - origin;
            float along = Vector3.Dot(toCentre, direction);
            float missSquared = toCentre.LengthSquared() - along * along;
            distance = along - MathF.Sqrt(MathF.Max(HitRadius * HitRadius - missSquared, 0.0f));
            return along > 0.0f && missSquared <= HitRadius * HitRadius;
        }

        public void Destroy() => EngineApi.DestroyEntity(entityId);
    }
}
