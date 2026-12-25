using System;
using System.Collections.Generic;
using System.Numerics;
using System.Runtime.InteropServices;
using Entities;
using Hastur.Bindings;
using Input;
using UI;
using World;

/// <summary>
/// Target Deck: a first-person drone hunt. A set of drones roams an enclosed
/// arena, scattering when they see you. Track down and destroy every one.
/// </summary>
public class Game
{
    private const string MapPath = "resources/Maps/target_deck.map";
    private const string RoundOverDocument = "game_over";

    private const int DroneCount = 16;
    private const int MenuDroneCount = 10;
    private const float MenuFlySeconds = 50.0f;      // One pass of the menu camera, there and back.
    // GameState values from GameStateManager.hpp.
    private const int MainMenuState = 0;
    private const int PausedState = 2;
    private const float MinSpawnDistance = 8.0f;     // Nothing starts in the player's face.
    private const float DroneSpacing = 4.0f;
    private const int SeekWhenLeft = 3;              // The last few drones come to the player.
    private const float ShotRange = 80.0f;
    private const float HitMarkerSeconds = 0.12f;
    private const float RoundEndDelay = 0.9f;        // Let the last explosion play before the end screen.
    private const float DefaultSensitivity = 0.0006f; // Radians per count of raw mouse motion.
    private const float SensitivityStep = 1.25f;      // Keys 1 / 2 divide / multiply by this.
    private const float MaxTurnPerFrame = 0.35f;     // Radians; anything larger is a cursor jump, not a hand movement.
    // GLFW cursor modes for EngineApi.SetCursorMode.
    private const int CursorNormal = 0x00034001;
    private const int CursorCaptured = 0x00034003;

    private enum RoundState { NotStarted, Running, Over }

    private static readonly Game instance = new Game();

    private readonly InputManager input = new InputManager();
    private readonly List<Drone> drones = new List<Drone>();
    private readonly Random random = new Random();

    private Player player;
    private FpsCamera camera;
    private Blaster blaster;
    private FreeCameraController freeCamera;
    private Level level;
    private Hud hud;

    private int shotSound;
    private int boomSound;
    private int clearSound;

    private RoundState state = RoundState.NotStarted;
    private float hitMarkerTimer;
    private float endTimer;
    private float messageTimer;
    private int droneTotal;
    private float mouseSensitivity = DefaultSensitivity;
    private bool roundOverButtonsWired;
    private bool freeCameraActive;
    private bool menuSceneActive;
    private float menuTime;

    static void Main(string[] args)
    {
        instance.Initialize();
    }

    private void Initialize()
    {
        if (!EngineApi.Initialize())
        {
            return;
        }
        // The engine has loaded the main menu by now.
        EngineApi.UI_SetElementText("main_menu", "tagline", $"");

        freeCamera = new FreeCameraController();
        player = new Player();
        blaster = new Blaster();
        // Created last so it is the main camera when the engine sizes the viewport.
        camera = new FpsCamera();

        unsafe
        {
            delegate* unmanaged<void> onEnter = &OnEnterPlaying;
            delegate* unmanaged<void> onExit = &OnExitPlaying;
            EngineApi.GameState_OnEnterPlaying((IntPtr)onEnter);
            EngineApi.GameState_OnExitPlaying((IntPtr)onExit);
        }

        EngineApi.Start();
    }

    /// <summary>Play begins either as a new round or by resuming from the pause menu (Esc).</summary>
    [UnmanagedCallersOnly]
    private static void OnEnterPlaying()
    {
        if (EngineApi.GameState_GetPreviousState() == PausedState)
        {
            instance.ResumeRound();
        }
        else
        {
            instance.StartRound();
        }
    }

    /// <summary>Leaving play for the pause menu or the round-over screen.</summary>
    [UnmanagedCallersOnly]
    private static void OnExitPlaying()
    {
        instance.hud?.Hide();
        EngineApi.SetCursorMode(CursorNormal); // Menus need the pointer back.
    }

    [UnmanagedCallersOnly]
    private static void OnRetryClicked() => EngineApi.GameState_StartGame();

    [UnmanagedCallersOnly]
    private static void OnMenuClicked() => EngineApi.GameState_ReturnToMainMenu();

    [UnmanagedCallersOnly(EntryPoint = "Game_Update")]
    public static void Update()
    {
        EngineApi.Update();
        if (EngineApi.GameState_IsPlaying())
        {
            instance.UpdatePlaying(EngineApi.GetDeltaTime());
        }
        else if (EngineApi.GameState_GetCurrentState() == MainMenuState)
        {
            instance.UpdateMenuScene(EngineApi.GetDeltaTime());
        }
    }

    /// <summary>One-time creation of everything that survives between rounds.</summary>
    private void BuildWorld()
    {
        level = new Level(MapPath);

        // The deck is sealed: no sun, and only a trace of ambient so that the
        // ceiling lamps, light strips and drones do the lighting.
        EngineApi.SetExposure(1.0f);
        EngineApi.SetAmbientIntensity(0.06f);

        hud = new Hud();

        shotSound = CreateSound("resources/Audio/shot.wav");
        boomSound = CreateSound("resources/Audio/boom.wav");
        clearSound = CreateSound("resources/Audio/clear.wav");
        EngineApi.Audio_SetVolume(shotSound, 0.55f);
    }

    private static int CreateSound(string clipPath)
    {
        int entity = EngineApi.CreateEntity("Sound");
        EngineApi.AddAudioSourceComponent(entity, clipPath);
        EngineApi.Audio_Set3D(entity, false);
        return entity;
    }

    /// <summary>
    /// Behind the main menu: a slow camera pass along the deck with a few
    /// drones roaming, so the menu sits on a live render of the level.
    /// </summary>
    private void UpdateMenuScene(float dt)
    {
        if (level == null)
        {
            BuildWorld();
        }
        if (!menuSceneActive)
        {
            menuSceneActive = true;
            menuTime = 0.0f;
            foreach (var drone in drones) drone.Destroy();
            drones.Clear();
            blaster.Hide();
            EngineApi.SetMainCamera(camera.GetEntityId());
            SpawnDrones(MenuDroneCount);
        }

        // Dolly along the open south side of the deck and back, looking
        // across it, with the view swaying gently.
        menuTime += dt;
        float along = 0.5f - 0.5f * MathF.Cos(menuTime * MathF.PI * 2.0f / MenuFlySeconds);
        Vector3 eye = Vector3.Lerp(level.TileCenter(9, 19), level.TileCenter(21, 19), along)
            + new Vector3(0, 2.4f, 0);
        float yaw = MathF.Atan2(-0.7f, -1.0f) + 0.3f * MathF.Sin(menuTime * 0.21f);
        camera.SetView(yaw, 0.12f + 0.04f * MathF.Sin(menuTime * 0.33f));
        camera.Update(dt, eye);

        foreach (var drone in drones)
        {
            drone.Update(dt, level, eye, false);
        }
    }

    private void StartRound()
    {
        if (level == null)
        {
            BuildWorld();
        }
        menuSceneActive = false;

        foreach (var drone in drones) drone.Destroy();
        drones.Clear();

        player.Respawn(level.TileCenter(level.PlayerStart.x, level.PlayerStart.z));
        camera.Reset(0.0f);
        camera.Update(0.0f, player.Eye);
        blaster.Reset();
        blaster.Update(0.0f, camera, 0.0f, true);
        EngineApi.SetMainCamera(camera.GetEntityId());
        freeCameraActive = false;
        EngineApi.SetCursorMode(CursorCaptured); // Mouse look.
        input.ResetMouse();

        hitMarkerTimer = 0.0f;
        endTimer = RoundEndDelay;
        state = RoundState.Running;

        SpawnDrones(DroneCount);
        droneTotal = drones.Count;

        hud.SetDronesLeft(drones.Count);
        hud.SetHitMarker(false);
        ShowMessage("Hunt down every drone.", 3.5f);
        hud.Show();
    }

    /// <summary>Back from the pause menu: the round carries on where it stopped.</summary>
    private void ResumeRound()
    {
        hud.Show();
        if (!freeCameraActive)
        {
            EngineApi.SetCursorMode(CursorCaptured);
        }
        input.ResetMouse(); // The cursor moved while the menu was up.
    }

    /// <summary>Scatters the drones over open tiles, away from the player and from each other.</summary>
    private void SpawnDrones(int count)
    {
        if (level.OpenTiles.Count == 0)
        {
            return; // Level already reported the problem.
        }
        for (int attempt = 0; attempt < 400 && drones.Count < count; attempt++)
        {
            var tile = level.OpenTiles[random.Next(level.OpenTiles.Count)];
            Vector3 at = level.TileCenter(tile.x, tile.z);
            if (Vector3.Distance(at, player.Position) < MinSpawnDistance)
            {
                continue;
            }

            bool crowded = false;
            foreach (var other in drones)
            {
                crowded |= Vector2.Distance(new Vector2(other.Position.X, other.Position.Z), new Vector2(at.X, at.Z)) < DroneSpacing;
            }
            if (crowded)
            {
                continue;
            }

            float height = 1.3f + (float)random.NextDouble() * (Level.CeilingY - 2.2f);
            drones.Add(new Drone(tile, height, level, random));
        }
    }

    private void UpdatePlaying(float dt)
    {
        input.Poll();

        if (input.WasPressed(Key.F))
        {
            EngineApi.SaveScreenshot($"screenshot_{DateTime.Now:yyyyMMdd_HHmmss}.png");
        }

        // Engine dev feature: O toggles physics off, which doubles as a paused
        // fly-camera mode for inspecting the scene.
        bool flying = !EngineApi.GetSimulatePhysics();
        if (flying != freeCameraActive)
        {
            freeCameraActive = flying;
            EngineApi.SetMainCamera(flying ? freeCamera.GetEntityId() : camera.GetEntityId());
            EngineApi.SetCursorMode(flying ? CursorNormal : CursorCaptured);
            input.ResetMouse();
        }
        if (flying)
        {
            UpdateFreeCamera(dt);
            return;
        }

        if (state != RoundState.Running)
        {
            return;
        }

        AdjustSensitivity();
        float turn = input.MouseDeltaX * mouseSensitivity;
        float tilt = input.MouseDeltaY * mouseSensitivity;
        if (MathF.Abs(turn) < MaxTurnPerFrame && MathF.Abs(tilt) < MaxTurnPerFrame)
        {
            camera.Turn(turn, tilt);
        }
        Vector3 move = ReadMoveInput();
        bool trigger = input.IsDown(Key.Mouse1);

        player.Update(dt, move, input.IsDown(Key.LeftShift), input.WasPressed(Key.Space));
        camera.Update(dt, player.Eye);
        blaster.Update(dt, camera, player.Speed, player.OnGround);

        bool seek = drones.Count <= SeekWhenLeft;
        foreach (var drone in drones)
        {
            drone.Update(dt, level, player.Eye, seek);
        }
        if (trigger)
        {
            Fire();
        }

        if (hitMarkerTimer > 0.0f && (hitMarkerTimer -= dt) <= 0.0f)
        {
            hud.SetHitMarker(false);
        }
        if (messageTimer > 0.0f && (messageTimer -= dt) <= 0.0f)
        {
            hud.SetMessage("");
        }

        // Everything keeps running for a moment after the last kill, so its
        // explosion plays out before the end screen covers it.
        if (drones.Count == 0 && (endTimer -= dt) <= 0.0f)
        {
            EndRound();
        }
    }

    /// <summary>Keys 1 and 2 lower and raise the mouse sensitivity; it is kept between rounds.</summary>
    private void AdjustSensitivity()
    {
        float factor = input.WasPressed(Key.Key1) ? 1.0f / SensitivityStep
            : input.WasPressed(Key.Key2) ? SensitivityStep
            : 1.0f;
        if (factor != 1.0f)
        {
            mouseSensitivity = Math.Clamp(mouseSensitivity * factor, DefaultSensitivity / 8.0f, DefaultSensitivity * 8.0f);
            ShowMessage($"Mouse sensitivity {mouseSensitivity / DefaultSensitivity * 100.0f:0}%", 1.5f);
        }
    }

    /// <summary>World-space move direction, relative to where the camera is facing.</summary>
    private Vector3 ReadMoveInput()
    {
        float ahead = 0, side = 0;
        if (input.IsDown(Key.W) || input.IsDown(Key.ArrowUp)) ahead += 1;
        if (input.IsDown(Key.S) || input.IsDown(Key.ArrowDown)) ahead -= 1;
        if (input.IsDown(Key.D) || input.IsDown(Key.ArrowRight)) side += 1;
        if (input.IsDown(Key.A) || input.IsDown(Key.ArrowLeft)) side -= 1;
        Vector3 forward = camera.Forward;
        return forward * ahead + Vector3.Cross(forward, Vector3.UnitY) * side;
    }

    /// <summary>One pull of the trigger: the shot is instant and stops at the first thing in its path.</summary>
    private void Fire()
    {
        if (!blaster.TryFire())
        {
            return;
        }
        camera.Kick(0.012f);
        EngineApi.Audio_SetPitch(shotSound, 0.94f + 0.12f * (float)random.NextDouble());
        EngineApi.Audio_Play(shotSound);

        // Aim from the eye along the crosshair; the tracer is drawn from the muzzle.
        Vector3 origin = camera.Position;
        Vector3 direction = camera.Front;
        float reach = level.RayToSolid(origin, direction, ShotRange);
        Drone struck = null;
        foreach (var drone in drones)
        {
            if (drone.RayHit(origin, direction, out float distance) && distance < reach)
            {
                reach = distance;
                struck = drone;
            }
        }
        blaster.ShowShot(origin + direction * reach);

        if (struck != null)
        {
            DestroyDrone(struck);
        }
    }

    private void DestroyDrone(Drone drone)
    {
        hud.SetHitMarker(true);
        hitMarkerTimer = HitMarkerSeconds;

        blaster.ShowBlast(drone.Position, 1.7f);
        EngineApi.Audio_SetPitch(boomSound, 0.9f + 0.25f * (float)random.NextDouble());
        EngineApi.Audio_Play(boomSound);

        drone.Destroy();
        drones.Remove(drone);
        hud.SetDronesLeft(drones.Count);
        if (drones.Count == SeekWhenLeft)
        {
            ShowMessage("The last few are coming for you.", 3.0f);
        }
    }

    private void UpdateFreeCamera(float dt)
    {
        if (input.IsDown(Key.W)) freeCamera.MoveForward();
        if (input.IsDown(Key.S)) freeCamera.MoveBackward();
        if (input.IsDown(Key.A)) freeCamera.MoveLeft();
        if (input.IsDown(Key.D)) freeCamera.MoveRight();
        if (input.IsDown(Key.Space)) freeCamera.MoveUp();
        if (input.IsDown(Key.LeftShift)) freeCamera.MoveDown();
        freeCamera.SetFastMode(input.IsDown(Key.Q));

        if (input.IsDown(Key.Mouse1))
        {
            unsafe
            {
                float deltaX = 0, deltaY = 0;
                EngineApi.GetMouseDelta((IntPtr)(&deltaX), (IntPtr)(&deltaY));
                freeCamera.HandleMouseMovement(deltaX, deltaY);
            }
        }
        freeCamera.Update(dt);
    }

    private void EndRound()
    {
        state = RoundState.Over;
        player.Halt();
        EngineApi.Audio_Play(clearSound);

        // Entering GameOver makes the engine load and show game_over.rml.
        EngineApi.GameState_GameOver();

        EngineApi.UI_SetElementText(RoundOverDocument, "result-title", "Deck clear");
        EngineApi.UI_SetElementText(RoundOverDocument, "result-detail", $"All {droneTotal} drones destroyed");

        if (!roundOverButtonsWired)
        {
            unsafe
            {
                delegate* unmanaged<void> retry = &OnRetryClicked;
                delegate* unmanaged<void> menu = &OnMenuClicked;
                EngineApi.UI_RegisterClickCallback(RoundOverDocument, "btn-retry", (IntPtr)retry);
                EngineApi.UI_RegisterClickCallback(RoundOverDocument, "btn-menu", (IntPtr)menu);
            }
            roundOverButtonsWired = true;
        }
    }

    private void ShowMessage(string text, float seconds)
    {
        hud.SetMessage(text);
        messageTimer = seconds;
    }
}
