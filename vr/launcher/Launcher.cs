using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32;

namespace GR2VR
{
    /// <summary>Everything between "Launch" and the game. The package carries only the VR files (vr\): the VR build of the
    /// port's game executable, the OpenXR loader and the mods; they go into the player's own port folder (the original
    /// executable is kept as out\tlg-probe.exe.original), so the saves, shader cache and settings there stay in use.</summary>
    public static class Launcher
    {
        /// <summary>The port version the VR executable was built from (its out\ libraries must match).</summary>
        public const string BuiltFor = "v2026.10.24-a2e69a1";

        static string Base => AppDomain.CurrentDomain.BaseDirectory;
        public static string VrDir => Path.Combine(Base, "vr");
        static string VrExe => Path.Combine(VrDir, "tlg-probe.exe");
        static string VrLoader => Path.Combine(VrDir, "libopenxr_loader.dll");
        static string VrMods => Path.Combine(VrDir, "mods");
        static readonly string[] OurMods = { "GR2_60FPS_illusion.xml", "GR2_RES_1440p.xml", "GR2_RES_4K.xml" };

        public static string LauncherSettingsPath =>
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "gr2-launcher", "settings.json");

        static string Out(string port) => Path.Combine(port, "out");
        static string Probe(string port) => Path.Combine(Out(port), "tlg-probe.exe");
        static string Backup(string port) => Path.Combine(Out(port), "tlg-probe.exe.original");
        static string Marker(string port) => Path.Combine(Out(port), "gr2vr-install.txt");
        public static string LogsDir(string port) => Path.Combine(Out(port), "logs");

        public static string Clean(string path) => (path ?? "").Trim().Trim('"');

        /// <summary>A saved path that no longer exists is tried again on this launcher's own drive: a removable drive gets
        /// another letter on another PC (H: on one, D: on the other) and the port, the game and the saves are usually on it.</summary>
        public static string Resolve(string path)
        {
            path = Clean(path);
            if (path.Length < 3 || Directory.Exists(path) || File.Exists(path)) return path;
            if (path[1] != ':' || !char.IsLetter(path[0])) return path;
            // this launcher's drive first, then every other ready drive (the launcher may live on C: and the port on the USB drive)
            var letters = new List<char>();
            var mine = Path.GetPathRoot(Base);
            if (!string.IsNullOrEmpty(mine) && char.IsLetter(mine[0])) letters.Add(char.ToUpperInvariant(mine[0]));
            try
            {
                foreach (var d in DriveInfo.GetDrives())
                    if (d.IsReady && char.IsLetter(d.Name[0]) && !letters.Contains(char.ToUpperInvariant(d.Name[0])))
                        letters.Add(char.ToUpperInvariant(d.Name[0]));
            }
            catch { }
            foreach (var letter in letters)
            {
                if (letter == char.ToUpperInvariant(path[0])) continue;
                var moved = letter + path.Substring(1);
                if (Directory.Exists(moved) || File.Exists(moved)) return moved;
            }
            return path;
        }

        /// <summary>The savedata folder a "save folder" setting points at: the folder itself when it is named savedata,
        /// else its savedata subfolder (a port's "user" folder). Null when there is none.</summary>
        public static string SaveDataDir(string path)
        {
            path = Resolve(path);
            if (path.Length == 0 || !Directory.Exists(path)) return null;
            if (string.Equals(Path.GetFileName(path.TrimEnd('\\', '/')), "savedata", StringComparison.OrdinalIgnoreCase)) return path;
            var sub = Path.Combine(path, "savedata");
            return Directory.Exists(sub) ? sub : null;
        }

        /// <summary>The saves in a savedata folder: count and newest write time (null when there are none).</summary>
        public static (int Count, DateTime? Newest) SaveInfo(string saveData)
        {
            try
            {
                var dirs = Directory.GetDirectories(saveData).SelectMany(Directory.GetDirectories).ToArray(); // <user id>\<title>
                if (dirs.Length == 0) return (0, null);
                var newest = dirs.SelectMany(d => Directory.GetFiles(d, "*", SearchOption.AllDirectories))
                                 .Select(File.GetLastWriteTime).DefaultIfEmpty(DateTime.MinValue).Max();
                return (dirs.Length, newest == DateTime.MinValue ? (DateTime?)null : newest);
            }
            catch { return (0, null); }
        }

        /// <summary>Folders that hold Gravity Rush 2 saves (user\savedata of a port install), on the drives of the port
        /// folder and of this launcher, one level deep: what "Find" proposes.</summary>
        public static List<string> FindSaveFolders(string port)
        {
            var found = new List<string>();
            var roots = new[] { Path.GetPathRoot(Resolve(port)), Path.GetPathRoot(Base) }
                .Where(r => !string.IsNullOrEmpty(r)).Distinct(StringComparer.OrdinalIgnoreCase);
            foreach (var root in roots)
            {
                IEnumerable<string> folders;
                try { folders = Directory.GetDirectories(root); } catch { continue; }
                foreach (var f in folders)
                {
                    var user = Path.Combine(f, "user");
                    var data = Path.Combine(user, "savedata");
                    try
                    {
                        if (Directory.Exists(data) && SaveInfo(data).Count > 0) found.Add(user);
                    }
                    catch { }
                }
            }
            return found.OrderByDescending(u => SaveInfo(Path.Combine(u, "savedata")).Newest ?? DateTime.MinValue).ToList();
        }

        public static string PackageProblem()
        {
            foreach (var f in new[] { VrExe, VrLoader, Path.Combine(VrMods, OurMods[0]) })
                if (!File.Exists(f))
                    return "The 'vr' folder next to GR2VR.exe is missing or incomplete (" + Path.GetFileName(f) + "). Unzip the whole package.";
            return null;
        }

        public static string PortProblem(string port)
        {
            port = Resolve(port);
            if (port.Length == 0) return "Pick the folder of the Gravity Rush 2 PC port (the one with 'Play Gravity Rush 2.exe').";
            if (!File.Exists(Path.Combine(port, "Play Gravity Rush 2.exe")))
                return "No 'Play Gravity Rush 2.exe' in this folder: pick the folder of the Gravity Rush 2 PC port.";
            if (!File.Exists(Probe(port)))
                return "This port folder has no out\\tlg-probe.exe: install or repair the PC port first.";
            return null;
        }

        public static string PortVersion(string port)
        {
            try
            {
                var f = Path.Combine(Resolve(port), "VERSION");
                return File.Exists(f) ? File.ReadAllText(f).Trim() : null;
            }
            catch { return null; }
        }

        /// <summary>The folder holding eboot.bin: the given one or its "Game" subfolder. Null if neither has it.</summary>
        public static string ResolveGameDir(string path)
        {
            path = Resolve(path);
            if (path.Length == 0) return null;
            foreach (var c in new[] { path, Path.Combine(path, "Game") })
                if (File.Exists(Path.Combine(c, "eboot.bin"))) return c;
            return null;
        }

        /// <summary>The game folder set in the port's own launcher, if it is valid.</summary>
        public static string LauncherGameDir()
        {
            var d = Json.ReadObject(LauncherSettingsPath);
            var g = Json.Str(d, "game_dir", null);
            return g == null ? null : ResolveGameDir(g.Replace('/', '\\'));
        }

        public static string ActiveOpenXrRuntime()
        {
            try
            {
                using (var key = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Khronos\OpenXR\1"))
                {
                    var manifest = key?.GetValue("ActiveRuntime") as string;
                    if (string.IsNullOrEmpty(manifest) || !File.Exists(manifest)) return null;
                    var name = Path.GetFileNameWithoutExtension(manifest);
                    var d = Json.ReadObject(manifest);
                    if (d != null && d.TryGetValue("runtime", out var r) && r is Dictionary<string, object> rt)
                        name = Json.Str(rt, "name", name);
                    return name;
                }
            }
            catch { return null; }
        }

        public static bool IsRunning() =>
            Process.GetProcessesByName("tlg-probe").Length > 0 || Process.GetProcessesByName("Play Gravity Rush 2").Length > 0;

        /// <summary>For the status line: whether the port's game executable is the VR one (size and date, no hashing).</summary>
        public static bool VrInstalled(string port)
        {
            try
            {
                var a = new FileInfo(Probe(Resolve(port)));
                var b = new FileInfo(VrExe);
                return a.Exists && b.Exists && a.Length == b.Length && a.LastWriteTimeUtc == b.LastWriteTimeUtc;
            }
            catch { return false; }
        }

        static string Sha(string file)
        {
            using (var s = File.OpenRead(file))
            using (var h = SHA256.Create())
                return BitConverter.ToString(h.ComputeHash(s)).Replace("-", "").ToLowerInvariant();
        }

        static Dictionary<string, string> ReadMarker(string port)
        {
            var d = new Dictionary<string, string>();
            try
            {
                foreach (var line in File.ReadAllLines(Marker(port)))
                {
                    var i = line.IndexOf('=');
                    if (i > 0) d[line.Substring(0, i).Trim()] = line.Substring(i + 1).Trim();
                }
            }
            catch { }
            return d;
        }

        /// <summary>Puts the VR executable and the OpenXR loader into the port. The original executable is copied to
        /// tlg-probe.exe.original first (an older VR build that this launcher installed is not taken for the original).</summary>
        static void InstallVr(string port)
        {
            var probe = Probe(port);
            var ours = Sha(VrExe);
            var current = Sha(probe);
            var marker = ReadMarker(port);
            var changed = false;
            if (!File.Exists(Marker(port)))
            {
                // the mods of ours that the player already had before: "Restore original" leaves those
                marker["premods"] = string.Join(",", OurMods.Where(f => File.Exists(Path.Combine(port, "user", "mods", f))));
                changed = true;
            }
            if (current != ours)
            {
                var olderVr = marker.TryGetValue("installed", out var installed) && installed == current;
                if (!olderVr)
                {
                    File.Copy(probe, Backup(port), true);
                    marker["original"] = current;
                }
                File.Copy(VrExe, probe, true);
                marker["installed"] = ours;
                marker["version"] = PortVersion(port) ?? "";
                changed = true;
            }
            if (changed)
                File.WriteAllText(Marker(port), string.Join("\r\n", marker.Select(kv => kv.Key + "=" + kv.Value)) + "\r\n",
                                  new UTF8Encoding(false));
            var loader = Path.Combine(Out(port), "libopenxr_loader.dll");
            if (!File.Exists(loader) || new FileInfo(loader).Length != new FileInfo(VrLoader).Length)
                File.Copy(VrLoader, loader, true);
        }

        static void InstallMods(string port, VrSettings s)
        {
            var target = Path.Combine(port, "user", "mods");
            Directory.CreateDirectory(target);
            foreach (var f in OurMods) File.Delete(Path.Combine(target, f));
            void Put(string f) => File.Copy(Path.Combine(VrMods, f), Path.Combine(target, f), true);
            if (s.Fps60) Put("GR2_60FPS_illusion.xml");
            if (s.Resolution == "1440") Put("GR2_RES_1440p.xml");
            else if (s.Resolution == "2160") Put("GR2_RES_4K.xml");
        }

        /// <summary>The port's original executable and launcher settings back, the VR mods out. Returns what was done.</summary>
        public static string Restore(string port)
        {
            port = Resolve(port);
            if (PortProblem(port) is string p) return p;
            if (IsRunning()) return "Gravity Rush 2 is running. Close it first.";
            var done = new List<string>();
            try
            {
                var installedHere = File.Exists(Marker(port)); // without it this launcher never touched the folder's mods
                var marker = ReadMarker(port);
                var keep = marker.TryGetValue("premods", out var pre) ? pre.Split(',') : OurMods;
                if (File.Exists(Backup(port)))
                {
                    File.Copy(Backup(port), Probe(port), true);
                    File.Delete(Backup(port));
                    done.Add("the port's original game executable is back");
                }
                var mods = Path.Combine(port, "user", "mods");
                var removed = 0;
                foreach (var f in OurMods)
                {
                    var path = Path.Combine(mods, f);
                    if (installedHere && !keep.Contains(f) && File.Exists(path)) { File.Delete(path); removed++; }
                }
                foreach (var f in keep.Where(f => f.Length > 0 && OurMods.Contains(f)))
                    if (!File.Exists(Path.Combine(mods, f)) && File.Exists(Path.Combine(VrMods, f)))
                        File.Copy(Path.Combine(VrMods, f), Path.Combine(mods, f)); // a patch of the player's that a launch swapped out
                if (removed > 0) done.Add("the 60 FPS / resolution mods this launcher added are removed");
                File.Delete(Marker(port));
                if (RestoreLauncherSettings()) done.Add("the port launcher's display mode, vsync and folders are as before the first VR launch");
            }
            catch (Exception e)
            {
                return "Could not restore everything: " + e.Message;
            }
            var text = done.Count == 0 ? "Nothing to restore: the port folder has no VR files from this launcher."
                                       : "Restored: " + string.Join("; ", done) + ".";
            Note("restore '" + port + "': " + text);
            return text;
        }

        /// <summary>The port launcher's settings.json: windowed, vsync off, the game folder and this port's system_lib
        /// (merged into what is there; a copy of the original is kept once).</summary>
        static readonly string[] ChangedKeys = { "game_dir", "system_lib_dir", "display_mode", "vsync" };
        static string SettingsBackup => LauncherSettingsPath + ".before-gr2vr";

        /// <summary>Puts back the values of the keys this launcher changes (the rest of the file stays as it is now).</summary>
        static bool RestoreLauncherSettings()
        {
            var backup = Json.ReadObject(SettingsBackup);
            if (backup == null) return false;
            var now = Json.ReadObject(LauncherSettingsPath) ?? new Dictionary<string, object>();
            foreach (var k in ChangedKeys)
            {
                if (backup.TryGetValue(k, out var v)) now[k] = v;
                else now.Remove(k);
            }
            Json.WriteObject(LauncherSettingsPath, now);
            File.Delete(SettingsBackup);
            return true;
        }

        static void WriteLauncherSettings(string port, string gameDir)
        {
            var path = LauncherSettingsPath;
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            var obj = Json.ReadObject(path) ?? new Dictionary<string, object>();
            if (File.Exists(path) && !File.Exists(SettingsBackup)) File.Copy(path, SettingsBackup);
            if (gameDir != null) obj["game_dir"] = gameDir.Replace('\\', '/');
            var systemLib = Path.Combine(port, "system_lib");
            if (Directory.Exists(systemLib)) obj["system_lib_dir"] = systemLib;
            obj["display_mode"] = "Windowed"; // VR shows the game in the headset; exclusive full screen minimises it
            obj["vsync"] = false;
            foreach (var kv in new Dictionary<string, object>
                     {
                         ["gs_outline_off"] = true, ["game_language"] = "en", ["ui_language"] = "auto", ["show_fps"] = false,
                         ["native_audio"] = true, ["stick_deadzone"] = 10, ["close_on_play"] = true, ["reopen_launcher"] = true,
                     })
                if (!obj.ContainsKey(kv.Key)) obj[kv.Key] = kv.Value;
            Json.WriteObject(path, obj);
        }

        static string N(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);

        /// <summary>The environment the VR layer reads (same as the portable package's Start-GR2-VR.ps1).</summary>
        public static Dictionary<string, string> BuildEnvironment(VrSettings s)
        {
            var e = new Dictionary<string, string> { ["GR2_VR"] = "1" };
            var outputRes = s.Resolution == "1440" ? "2560x1440" : s.Resolution == "2160" ? "3840x2160" : null;
            if (outputRes != null) e["GR2_OUTPUT_RES"] = outputRes;
            var eye = s.EyeHeight ?? (s.Resolution == "1440" ? (int?)1440 : null);
            if (eye != null) e["GR2_VR_EYE_HEIGHT"] = eye.Value.ToString(CultureInfo.InvariantCulture);
            if (s.Stereo != "mono") e["GR2_VR_STEREO"] = "mv";
            if (s.IpdMeters is double ipd) e["GR2_VR_IPD"] = N(ipd);
            e["GR2_VR_SCALE"] = N(s.WorldScale);
            e["GR2_VR_CAMERA"] = s.CameraMode == "stick" ? "stick" : "head";
            e["GR2_VR_HEAD_PIVOT"] = N(s.HeadPivot);
            e["GR2_VR_HEAD_PIVOT_PITCH"] = N(s.HeadPivotPitch);
            e["GR2_VR_HEAD_MIN_ELEV"] = N(s.HeadMinElevation);
            e["GR2_VR_HEAD_POS"] = s.HeadPosition ? "1" : "0";
            e["GR2_VR_HEAD_LEVEL"] = s.HeadLevel ? "1" : "0";
            e["GR2_VR_HUD"] = s.Hud == "screen" ? "screen" : "world";
            e["GR2_VR_HUD_SCALE"] = N(s.HudScale);
            e["GR2_VR_UI_SCALE"] = s.UiScale;
            e["GR2_VR_UI_MARGIN"] = N(s.UiMargin);
            e["GR2_VR_UI_VS"] = s.UiVertexShaders;
            e["GR2_VR_FOV"] = s.FovScale;
            e["GR2_VR_FOV_LOCK"] = s.FovLock ? "1" : "0";
            e["GR2_VR_FOV_LEVITATE"] = s.FovScaleLevitate;
            e["GR2_VR_ZOOM"] = s.Zoom;
            e["GR2_VR_ZOOM_FILL"] = N(s.ZoomFill);
            e["GR2_VR_FOLLOW_GAIN"] = N(s.FollowSpeed);
            e["GR2_VR_KAT_UP"] = s.FollowKatUp ? "1" : "0";
            e["GR2_VR_LOG"] = s.DebugLog ? "1" : "0";   // basic log by default (see gr2_vr.cpp Verbose)
            e["TLG_FRAME_STATS"] = s.DebugLog ? "1" : "0"; // the port's periodic statistics (its launcher would set 1)
            if (!string.IsNullOrWhiteSpace(s.SaveDir) && SaveDataDir(s.SaveDir) is string saves) e["GR2_SAVE_DIR"] = saves;
            var icon = Path.Combine(VrDir, "window_icon.bmp");
            if (File.Exists(icon)) e["TLG_WINDOW_ICON"] = icon;
            e["GR2_VR_MOTION_BLUR"] = s.MotionBlur ? "1" : "0";
            if (!string.IsNullOrWhiteSpace(s.OpenXrRuntimeJson)) e["XR_RUNTIME_JSON"] = Clean(s.OpenXrRuntimeJson);
            return e;
        }

        static string LogPath => Path.Combine(Base, "gr2vr-launcher.log");

        /// <summary>One line per event in gr2vr-launcher.log next to GR2VR.exe (kept short: the last 200 lines).</summary>
        public static void Note(string text)
        {
            try
            {
                var lines = File.Exists(LogPath) ? File.ReadAllLines(LogPath).ToList() : new List<string>();
                lines.Add(DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture) + "  " + text);
                if (lines.Count > 200) lines.RemoveRange(0, lines.Count - 200);
                File.WriteAllLines(LogPath, lines, new UTF8Encoding(false));
            }
            catch { }
        }

        /// <summary>Prepares everything and starts the game. Returns an error text, or null on success.</summary>
        public static string Launch(VrSettings s)
        {
            Note("launch: port '" + Resolve(s.PortDir) + "' (" + (PortVersion(Resolve(s.PortDir)) ?? "no VERSION") + "), game '" +
                 (string.IsNullOrWhiteSpace(s.GameDir) ? "from the port launcher: " + (LauncherGameDir() ?? "none") : Resolve(s.GameDir)) +
                 "', saves '" + (string.IsNullOrWhiteSpace(s.SaveDir) ? "the port's own" : (SaveDataDir(s.SaveDir) ?? s.SaveDir + " (no savedata)")) +
                 "', log " + (s.DebugLog ? "debug" : "basic"));
            var result = LaunchInner(s);
            Note(result == null ? "launch: started" : "launch: " + result);
            return result;
        }

        static string LaunchInner(VrSettings s)
        {
            if (PackageProblem() is string pkg) return pkg;
            var port = Resolve(s.PortDir);
            if (PortProblem(port) is string p) return p;
            string gameDir = null;
            if (!string.IsNullOrWhiteSpace(s.GameDir))
            {
                gameDir = ResolveGameDir(Resolve(s.GameDir));
                if (gameDir == null) return "No eboot.bin in the game folder you set (nor in its 'Game' subfolder).";
            }
            else
            {
                // the port launcher's own game folder, on this PC's drive letter (written back below so its check passes)
                gameDir = LauncherGameDir();
                if (gameDir == null)
                    return "The port's launcher has no valid game folder yet: set the game folder here (the one with eboot.bin).";
            }
            if (!string.IsNullOrWhiteSpace(s.SaveDir) && SaveDataDir(s.SaveDir) == null)
                return "The save folder you set has no 'savedata' folder (pick the folder with your saves, or clear the field).";
            if (IsRunning()) return "Gravity Rush 2 is already running. Close it first.";
            try
            {
                InstallVr(port);
                InstallMods(port, s);
                WriteLauncherSettings(port, gameDir);
                File.Delete(Path.Combine(port, ".gr2-launcher.lock")); // a stale lock stops the port's launcher
                var psi = new ProcessStartInfo(Path.Combine(port, "Play Gravity Rush 2.exe"))
                {
                    WorkingDirectory = port,
                    UseShellExecute = false,
                };
                // variables of older builds or a previous session must not leak in
                foreach (var name in psi.Environment.Keys.ToList())
                    if (name.StartsWith("GR2_VR", StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(name, "XR_RUNTIME_JSON", StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(name, "GR2_OUTPUT_RES", StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(name, "GR2_NEO", StringComparison.OrdinalIgnoreCase))
                        psi.Environment.Remove(name);
                foreach (var kv in BuildEnvironment(s)) psi.Environment[kv.Key] = kv.Value;
                Process.Start(psi);
                return null;
            }
            catch (Exception e)
            {
                return "Could not start the game: " + e.Message;
            }
        }
    }
}
