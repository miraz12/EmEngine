using System;
using Hastur.Bindings;

namespace Input
{
    // Must match the engine's KEY enum in InputManager.hpp.
    public enum Key
    {
        Escape,
        W,
        A,
        S,
        D,
        Space,
        F,
        O,
        T,
        ArrowUp,
        ArrowDown,
        ArrowRight,
        ArrowLeft,
        Mouse1,
        Key1,
        Key2,
        Key3,
        Key4,
        LeftShift,
        Q,
        E,
    }

    /// <summary>Per-frame snapshot of the engine's held keys.</summary>
    public sealed class InputManager
    {
        private const int KeyCount = (int)Key.E + 1;
        private bool[] down = new bool[KeyCount];
        private bool[] previous = new bool[KeyCount];
        private float mouseX;
        private float mouseY;
        private bool mouseKnown;

        /// <summary>
        /// Cursor movement since the previous Poll (+X right, +Y down), in cursor
        /// units: screen pixels normally, raw device counts while the cursor is
        /// captured (the engine enables raw motion then).
        /// </summary>
        public float MouseDeltaX { get; private set; }
        public float MouseDeltaY { get; private set; }

        public void Poll()
        {
            (down, previous) = (previous, down);
            Array.Clear(down);

            int count = EngineApi.GetPressed(out IntPtr keys);
            unsafe
            {
                float x = 0, y = 0;
                EngineApi.GetMousePosition((IntPtr)(&x), (IntPtr)(&y));
                MouseDeltaX = mouseKnown ? x - mouseX : 0.0f;
                MouseDeltaY = mouseKnown ? y - mouseY : 0.0f;
                mouseX = x;
                mouseY = y;
                mouseKnown = true;

                int* held = (int*)keys;
                for (int i = 0; i < count; i++)
                {
                    if ((uint)held[i] < KeyCount)
                    {
                        down[held[i]] = true;
                    }
                }
            }
        }

        /// <summary>Forget the last cursor position so the next Poll reports no movement
        /// (call when the cursor mode changes and the position jumps).</summary>
        public void ResetMouse() => mouseKnown = false;

        public bool IsDown(Key key) => down[(int)key];

        public bool WasPressed(Key key) => down[(int)key] && !previous[(int)key];
    }
}
