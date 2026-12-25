using System;
using System.Numerics;
using Hastur.Bindings;

namespace Entities
{
    /// <summary>
    /// The player's body: a physics capsule with no model, since the view is
    /// first person. Movement input arrives in world space; the game derives
    /// it from where the camera is facing.
    /// </summary>
    public sealed class Player
    {
        private const float RunSpeed = 6.0f;
        private const float SprintSpeed = 9.0f;
        private const float Acceleration = 14.0f;
        private const float Deceleration = 16.0f;
        private const float AirControl = 0.3f;
        private const float JumpVelocity = 4.5f;

        // Capsule from PhysicsSystem at scale 1: radius 0.5 + half-height 0.25.
        private const float CapsuleHalfHeight = 0.75f;
        private const float EyeAboveCentre = 0.65f;

        private readonly int entityId;

        /// <summary>Centre of the capsule.</summary>
        public Vector3 Position { get; private set; }
        public Vector3 Eye => Position + new Vector3(0, EyeAboveCentre, 0);
        /// <summary>Ground speed in m/s, for view bob.</summary>
        public float Speed { get; private set; }
        public bool OnGround { get; private set; }

        public Player()
        {
            entityId = EngineApi.CreateEntity("Player");
            EngineApi.AddPositionComponent(entityId,
                new float[] { 0, 3.0f, 0 },
                new float[] { 1, 1, 1 },
                new float[] { 0, 0, 0 });
            EngineApi.AddPhysicsComponent(entityId, 70.0f, 2); // 2 = capsule
        }

        /// <summary>Place the player standing on the ground at a point, at rest.</summary>
        public void Respawn(Vector3 groundPosition)
        {
            Position = groundPosition + new Vector3(0, CapsuleHalfHeight + 0.05f, 0);
            EngineApi.SetPhysicsTransform(entityId, Position.X, Position.Y, Position.Z, 0, 0, 0, 1);
            EngineApi.SetPosition(entityId, Position.X, Position.Y, Position.Z);
            EngineApi.SetVelocity(entityId, 0, 0, 0);
            Speed = 0.0f;
        }

        /// <summary>Stop dead (used when the round ends).</summary>
        public void Halt()
        {
            EngineApi.SetVelocity(entityId, 0, 0, 0);
            Speed = 0.0f;
        }

        public void Update(float dt, Vector3 moveDirection, bool sprintHeld, bool jumpPressed)
        {
            Vector3 velocity;
            unsafe
            {
                float x, y, z;
                EngineApi.GetPosition(entityId, (IntPtr)(&x), (IntPtr)(&y), (IntPtr)(&z));
                Position = new Vector3(x, y, z);

                float* v = stackalloc float[3];
                EngineApi.GetVelocity(entityId, (IntPtr)v);
                velocity = new Vector3(v[0], v[1], v[2]);
            }

            OnGround = EngineApi.EntityOnGround(entityId);
            bool moving = moveDirection.LengthSquared() > 0.01f;

            if (jumpPressed && OnGround && velocity.Y <= 0.1f)
            {
                EngineApi.SetVelocity(entityId, velocity.X, JumpVelocity, velocity.Z);
            }

            Vector3 horizontal = new Vector3(velocity.X, 0, velocity.Z);
            if (moving)
            {
                Vector3 target = Vector3.Normalize(moveDirection) * (sprintHeld ? SprintSpeed : RunSpeed);
                float rate = OnGround ? Acceleration : Acceleration * AirControl;
                horizontal += (target - horizontal) * MathF.Min(rate * dt, 1.0f);
            }
            else if (OnGround)
            {
                float speed = horizontal.Length();
                horizontal = speed > 0.001f
                    ? horizontal * (MathF.Max(speed - Deceleration * dt, 0.0f) / speed)
                    : Vector3.Zero;
            }

            Speed = horizontal.Length();
            // Horizontal only, so gravity keeps ownership of the vertical velocity.
            EngineApi.SetHorizontalVelocity(entityId, horizontal.X, horizontal.Z);
        }
    }
}
