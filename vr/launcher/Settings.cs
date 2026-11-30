using System;
using System.Collections.Generic;
using System.IO;

namespace GR2VR
{
    /// <summary>The launcher's settings (gr2vr.json next to GR2VR.exe). Same keys and meaning as the portable package's
    /// gr2vr.json; the defaults are the settings tuned with the real headset (2026-11).</summary>
    public sealed class VrSettings
    {
        public string PortDir = "";            // the Gravity Rush 2 PC port (the folder with "Play Gravity Rush 2.exe")
        public string GameDir;                 // null = the one set in the port's own launcher
        public string SaveDir;                 // null = the port's own user\savedata; else a savedata folder or a folder with one
        public string Resolution = "2160";     // render size per eye: 1080, 1440, 2160
        public int? EyeHeight;                 // headset image height (null = the render's own)
        public bool Fps60 = true;
        public string Stereo = "native";       // native (both eyes every frame) | mono
        public double? IpdMeters;              // null = the headset's
        public double WorldScale = 1.0;        // game units per metre
        public string CameraMode = "head";     // head (the head turns the view) | stick (the head steers the game camera)
        public double HeadPivot = 1.0;         // head turns orbit around Kat (1) or turn in place (0)
        public double HeadPivotPitch = 1.0;    // the same for looking up / down
        public double HeadMinElevation = -5;   // the orbit never takes the camera lower than this under Kat (deg)
        public bool HeadPosition = true;       // leaning moves the camera
        public bool HeadLevel;                 // drop the game camera's own up/down angle (level horizon)
        public string Hud = "world";           // world (in front of the game camera) | screen (fixed in the view)
        public double HudScale = 1.0;
        public string UiScale = "auto";        // hud screen: "auto" or 0.2..1
        public double UiMargin = 0.92;
        public string UiVertexShaders = "7ff3ec61,239eaa3a,591e6b63,13c2ea85";
        public string FovScale = "1.5";        // "auto" (the headset's own) or a factor
        public bool FovLock = true;
        public string FovScaleLevitate = "auto"; // auto | same | a factor
        public string Zoom = "auto";
        public double ZoomFill = 1.0;
        public double FollowSpeed = 1.0;       // camera_mode stick
        public bool FollowKatUp = true;        // camera_mode stick
        public string OpenXrRuntimeJson;       // null = the system's active OpenXR runtime
        public bool DebugLog;                  // debug log: periodic telemetry (off: basic log, start-up / warnings / crashes)
        public bool MotionBlur;                // the game's camera motion blur (off: head turns would smear the picture)

        public static string FilePath => Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "gr2vr.json");

        public static VrSettings Load()
        {
            var d = Json.ReadObject(FilePath);
            var s = new VrSettings();
            if (d == null) return s;
            s.PortDir = Json.Str(d, "port_dir", s.PortDir);
            s.GameDir = Json.Str(d, "game_dir", null);
            s.Resolution = Json.Str(d, "resolution", s.Resolution);
            var eye = Json.NumOrNull(d, "eye_height");
            s.EyeHeight = eye.HasValue ? (int?)(int)eye.Value : null;
            s.Fps60 = Json.Bool(d, "fps60", s.Fps60);
            s.Stereo = Json.Str(d, "stereo", s.Stereo);
            s.IpdMeters = Json.NumOrNull(d, "ipd_meters");
            s.WorldScale = Json.Num(d, "world_scale", s.WorldScale);
            s.CameraMode = Json.Str(d, "camera_mode", s.CameraMode);
            s.HeadPivot = Json.Num(d, "head_pivot", s.HeadPivot);
            s.HeadPivotPitch = Json.Num(d, "head_pivot_pitch", s.HeadPivotPitch);
            s.HeadMinElevation = Json.Num(d, "head_min_elevation", s.HeadMinElevation);
            s.HeadPosition = Json.Bool(d, "head_position", s.HeadPosition);
            s.HeadLevel = Json.Bool(d, "head_level", s.HeadLevel);
            s.Hud = Json.Str(d, "hud", s.Hud);
            s.HudScale = Json.Num(d, "hud_scale", s.HudScale);
            s.UiScale = Json.Str(d, "ui_scale", s.UiScale);
            s.UiMargin = Json.Num(d, "ui_margin", s.UiMargin);
            s.UiVertexShaders = Json.Str(d, "ui_vertex_shaders", s.UiVertexShaders);
            s.FovScale = Json.Str(d, "fov_scale", s.FovScale);
            s.FovLock = Json.Bool(d, "fov_lock", s.FovLock);
            s.FovScaleLevitate = Json.Str(d, "fov_scale_levitate", s.FovScaleLevitate);
            s.Zoom = Json.Str(d, "zoom", s.Zoom);
            s.ZoomFill = Json.Num(d, "zoom_fill", s.ZoomFill);
            s.FollowSpeed = Json.Num(d, "follow_speed", s.FollowSpeed);
            s.FollowKatUp = Json.Bool(d, "follow_kat_up", s.FollowKatUp);
            s.OpenXrRuntimeJson = Json.Str(d, "openxr_runtime_json", null);
            s.DebugLog = Json.Bool(d, "debug_log", s.DebugLog); // "detailed_log" (v0.1-0.2, on by default) is not carried over
            s.SaveDir = Json.Str(d, "save_dir", null);
            s.MotionBlur = Json.Bool(d, "motion_blur", s.MotionBlur);
            return s;
        }

        public void Save()
        {
            var d = new Dictionary<string, object>
            {
                ["port_dir"] = PortDir,
                ["game_dir"] = string.IsNullOrWhiteSpace(GameDir) ? null : GameDir,
                ["save_dir"] = string.IsNullOrWhiteSpace(SaveDir) ? null : SaveDir,
                ["resolution"] = Resolution,
                ["eye_height"] = EyeHeight,
                ["fps60"] = Fps60,
                ["stereo"] = Stereo,
                ["ipd_meters"] = IpdMeters,
                ["world_scale"] = WorldScale,
                ["camera_mode"] = CameraMode,
                ["head_pivot"] = HeadPivot,
                ["head_pivot_pitch"] = HeadPivotPitch,
                ["head_min_elevation"] = HeadMinElevation,
                ["head_position"] = HeadPosition,
                ["head_level"] = HeadLevel,
                ["hud"] = Hud,
                ["hud_scale"] = HudScale,
                ["ui_scale"] = UiScale,
                ["ui_margin"] = UiMargin,
                ["ui_vertex_shaders"] = UiVertexShaders,
                ["fov_scale"] = FovScale,
                ["fov_lock"] = FovLock,
                ["fov_scale_levitate"] = FovScaleLevitate,
                ["zoom"] = Zoom,
                ["zoom_fill"] = ZoomFill,
                ["follow_speed"] = FollowSpeed,
                ["follow_kat_up"] = FollowKatUp,
                ["openxr_runtime_json"] = string.IsNullOrWhiteSpace(OpenXrRuntimeJson) ? null : OpenXrRuntimeJson,
                ["debug_log"] = DebugLog,
                ["motion_blur"] = MotionBlur,
            };
            try { Json.WriteObject(FilePath, d); } catch { /* read-only folder: the settings just are not kept */ }
        }
    }
}
