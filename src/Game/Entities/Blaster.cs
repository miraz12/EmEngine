using System;
using System.Numerics;
using Hastur.Bindings;
using World;

namespace Entities
{
    /// <summary>
    /// The player's weapon: the first-person model, its rate of fire, and the effects
    /// of firing (tracer beam, muzzle light, explosion flash). It decides
    /// whether a shot may be fired; the game decides what the shot hits.
    /// </summary>
    public sealed class Blaster
    {
        private const float ShotInterval = 0.14f;
        private const float BeamSeconds = 0.06f;
        private const float BeamWidth = 0.016f;
        private const float FlashSeconds = 0.07f;
        private const float BlastSeconds = 0.22f;
        // Where the model sits relative to the eye: right, down, forward.
        private static readonly Vector3 Hold = new Vector3(0.19f, -0.16f, 0.40f);
        private const float GunScale = 0.7f;
        private const float MuzzleAhead = 0.40f * GunScale;   // Muzzle along the model's +Z.
        private static readonly Vector3 Hidden = new Vector3(0, -60, 0);

        private readonly int gun;
        private readonly int beam;
        private readonly int flash;
        private readonly int blast;

        private float cooldown;
        private float recoil;
        private float bob;
        private float beamTimer;
        private float flashTimer;
        private float blastTimer;
        private Vector3 blastAt;
        private float blastSize;

        public Vector3 Muzzle { get; private set; }

        public Blaster()
        {
            gun = Spawn("Blaster", "blaster.glb");
            EngineApi.SetScale(gun, GunScale, GunScale, GunScale);
            beam = Spawn("Beam", "beam.glb");
            blast = Spawn("Blast", "blast.glb");

            flash = EngineApi.CreateEntity("MuzzleFlash");
            EngineApi.AddPositionComponent(flash,
                new float[] { Hidden.X, Hidden.Y, Hidden.Z }, new float[] { 1, 1, 1 }, new float[] { 0, 0, 0 });
            EngineApi.AddPointLight(flash, 0, 0, 0, 1.0f, 0.0f, 3.0f, Hidden.X, Hidden.Y, Hidden.Z);
            EngineApi.SetPointLightRadius(flash, 4.0f);
        }

        private static int Spawn(string name, string model)
        {
            int entity = EngineApi.CreateEntity(name);
            EngineApi.AddPositionComponent(entity,
                new float[] { Hidden.X, Hidden.Y, Hidden.Z }, new float[] { 1, 1, 1 }, new float[] { 0, 0, 0 });
            EngineApi.AddGraphicsComponent(entity, Level.ModelDir + model);
            return entity;
        }

        public void Reset()
        {
            cooldown = recoil = beamTimer = flashTimer = blastTimer = 0.0f;
            Place(beam, Hidden);
            Place(blast, Hidden);
            EngineApi.SetPointLightColor(flash, 0, 0, 0);
        }

        /// <summary>Put the gun and its effects out of sight (while the menu is up).</summary>
        public void Hide()
        {
            Reset();
            Place(gun, Hidden);
        }

        /// <summary>Call while the trigger is held. Returns true when a shot leaves the barrel this frame.</summary>
        public bool TryFire()
        {
            if (cooldown > 0.0f)
            {
                return false;
            }
            cooldown = ShotInterval;
            recoil = 1.0f;
            return true;
        }

        /// <summary>Draw the tracer from the muzzle to where the shot landed.</summary>
        public void ShowShot(Vector3 hitPoint)
        {
            Vector3 along = hitPoint - Muzzle;
            float length = along.Length();
            if (length > 0.05f)
            {
                Quaternion aim = FpsCamera.LookRotation(along, Vector3.UnitY);
                Place(beam, Muzzle);
                EngineApi.SetRotationQuat(beam, aim.X, aim.Y, aim.Z, aim.W);
                EngineApi.SetScale(beam, BeamWidth, BeamWidth, length);
                beamTimer = BeamSeconds;
            }
            flashTimer = FlashSeconds;
        }

        /// <summary>An expanding fireball where a drone was destroyed.</summary>
        public void ShowBlast(Vector3 at, float size)
        {
            blastAt = at;
            blastSize = size;
            blastTimer = BlastSeconds;
        }

        public void Update(float dt, FpsCamera camera, float moveSpeed, bool onGround)
        {
            cooldown = MathF.Max(cooldown - dt, 0.0f);
            recoil *= MathF.Exp(-16.0f * dt);

            // Sway with the player's stride.
            bob += dt * (onGround ? moveSpeed : 0.0f) * 1.5f;
            float stride = MathF.Min(moveSpeed / 6.0f, 1.5f);
            Vector3 hold = Hold;
            hold.X += MathF.Sin(bob) * 0.008f * stride;
            hold.Y += MathF.Abs(MathF.Cos(bob)) * 0.010f * stride;
            hold.Z -= recoil * 0.04f;

            Vector3 origin = camera.Position + camera.Right * hold.X + camera.Up * hold.Y + camera.Front * hold.Z;
            // Aim the barrel at a point far along the crosshair so shots look like they leave it.
            Vector3 barrel = Vector3.Normalize(camera.Position + camera.Front * 30.0f - origin)
                + camera.Up * (recoil * 0.12f);
            Quaternion q = FpsCamera.LookRotation(barrel, camera.Up);
            Place(gun, origin);
            EngineApi.SetRotationQuat(gun, q.X, q.Y, q.Z, q.W);
            Muzzle = origin + Vector3.Normalize(barrel) * MuzzleAhead + camera.Up * (0.014f * GunScale);

            if (beamTimer > 0.0f && (beamTimer -= dt) <= 0.0f)
            {
                Place(beam, Hidden);
            }

            if (flashTimer > 0.0f)
            {
                flashTimer -= dt;
                float k = MathF.Max(flashTimer / FlashSeconds, 0.0f);
                EngineApi.SetPointLightPosition(flash, Muzzle.X, Muzzle.Y, Muzzle.Z);
                EngineApi.SetPointLightColor(flash, 3.0f * k, 12.0f * k, 16.0f * k);
            }

            if (blastTimer > 0.0f)
            {
                blastTimer -= dt;
                if (blastTimer <= 0.0f)
                {
                    Place(blast, Hidden);
                }
                else
                {
                    float grown = 1.0f - blastTimer / BlastSeconds;
                    float size = blastSize * (0.4f + 1.4f * MathF.Sqrt(grown)) * (grown > 0.7f ? (1.0f - grown) / 0.3f : 1.0f);
                    Place(blast, blastAt);
                    EngineApi.SetScale(blast, size, size, size);
                }
            }
        }

        private static void Place(int entity, Vector3 at) => EngineApi.SetPosition(entity, at.X, at.Y, at.Z);
    }
}
