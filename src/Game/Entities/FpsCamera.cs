using System;
using System.Numerics;
using Hastur.Bindings;

namespace Entities
{
    /// <summary>First-person view: sits at the player's eyes and turns with the mouse.</summary>
    public sealed class FpsCamera
    {
        private const float MaxPitch = 1.45f; // Radians either side of level.

        private readonly int entityId;
        private float yaw;
        private float pitch; // Positive looks down.
        private float kick;  // Recoil: a brief upward nudge that settles back.

        public Vector3 Position { get; private set; }
        public Vector3 Front { get; private set; } = Vector3.UnitZ;
        public Vector3 Up { get; private set; } = Vector3.UnitY;
        /// <summary>Screen-right.</summary>
        public Vector3 Right { get; private set; } = -Vector3.UnitX;
        /// <summary>Facing direction flattened onto the ground; "forward" for movement input.</summary>
        public Vector3 Forward => new Vector3(MathF.Sin(yaw), 0, MathF.Cos(yaw));

        public FpsCamera()
        {
            entityId = EngineApi.CreateEntity("FpsCamera");
            EngineApi.AddPositionComponent(entityId,
                new float[] { 0, 2, 0 }, new float[] { 1, 1, 1 }, new float[] { 0, 0, 0 });
            EngineApi.AddCameraComponent(entityId, true, new float[] { 0, 0, 0 });
            EngineApi.SetCameraFov(entityId, 75.0f);
            EngineApi.SetCameraNearPlane(entityId, 0.05f); // The blaster sits close to the lens.
            EngineApi.SetCameraFarPlane(entityId, 120.0f);
        }

        public int GetEntityId() => entityId;

        public void Reset(float newYaw)
        {
            yaw = newYaw;
            pitch = 0.0f;
            kick = 0.0f;
        }

        /// <summary>Point the view directly (used by the menu's fly-through).</summary>
        public void SetView(float newYaw, float newPitch)
        {
            yaw = newYaw;
            pitch = Math.Clamp(newPitch, -MaxPitch, MaxPitch);
            kick = 0.0f;
        }

        /// <summary>Positive yawRight turns the view right, positive pitchDown tilts it down.</summary>
        public void Turn(float yawRight, float pitchDown)
        {
            yaw -= yawRight; // Right is clockwise seen from above, which is decreasing yaw here.
            pitch = Math.Clamp(pitch + pitchDown, -MaxPitch, MaxPitch);
        }

        public void Kick(float radians) => kick += radians;

        public void Update(float dt, Vector3 eyePosition)
        {
            kick *= MathF.Exp(-14.0f * dt);
            float p = pitch - kick;
            Position = eyePosition;
            Front = new Vector3(MathF.Sin(yaw) * MathF.Cos(p), -MathF.Sin(p), MathF.Cos(yaw) * MathF.Cos(p));
            Right = Vector3.Normalize(Vector3.Cross(Front, Vector3.UnitY));
            Up = Vector3.Cross(Right, Front);
            EngineApi.SetPosition(entityId, Position.X, Position.Y, Position.Z);
            EngineApi.SetCameraOrientation(entityId, Front.X, Front.Y, Front.Z, Up.X, Up.Y, Up.Z);
        }

        /// <summary>
        /// Rotation taking a model's +Z onto `forward` and its +Y as near `up`
        /// as possible, in the engine's (x, y, z, w) order.
        /// </summary>
        public static Quaternion LookRotation(Vector3 forward, Vector3 up)
        {
            Vector3 z = Vector3.Normalize(forward);
            Vector3 x = Vector3.Cross(up, z);
            x = x.LengthSquared() < 1e-6f ? Vector3.UnitX : Vector3.Normalize(x);
            Vector3 y = Vector3.Cross(z, x);
            var m = new Matrix4x4(
                x.X, x.Y, x.Z, 0,
                y.X, y.Y, y.Z, 0,
                z.X, z.Y, z.Z, 0,
                0, 0, 0, 1);
            return Quaternion.CreateFromRotationMatrix(m);
        }
    }
}
