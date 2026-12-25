using Hastur.Bindings;

namespace UI
{
    /// <summary>
    /// In-game overlay (resources/ui/hud.rml). Setters skip the engine call when
    /// the value on screen would not change, so they are safe to call every frame.
    /// </summary>
    public sealed class Hud
    {
        private const string Document = "hud";

        private string drones = "";
        private string message = "";
        private bool hitMarker;

        public Hud()
        {
            EngineApi.UI_LoadDocument("hud.rml", Document);
        }

        public void Show() => EngineApi.UI_ShowDocument(Document);

        public void Hide() => EngineApi.UI_HideDocument(Document);

        public void SetDronesLeft(int count) => Set("drones", ref drones, count == 1 ? "1 DRONE LEFT" : $"{count} DRONES LEFT");

        public void SetMessage(string text) => Set("message", ref message, text);

        /// <summary>Flash the crosshair to confirm a hit.</summary>
        public void SetHitMarker(bool on)
        {
            if (on != hitMarker)
            {
                hitMarker = on;
                EngineApi.UI_SetElementProperty(Document, "crosshair-dot", "background-color", on ? "#FF5A36" : "#E8FBFF");
                EngineApi.UI_SetElementProperty(Document, "crosshair-ring", "border-color", on ? "#FF5A36" : "#E8FBFF90");
            }
        }

        private static void Set(string elementId, ref string current, string value)
        {
            if (value != current)
            {
                current = value;
                EngineApi.UI_SetElementText(Document, elementId, value);
            }
        }
    }
}
