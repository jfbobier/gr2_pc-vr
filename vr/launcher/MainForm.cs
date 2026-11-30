using System;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows.Forms;

namespace GR2VR
{
    /// <summary>One wide window, everything visible without scrolling: folders on top, three setting groups side by side,
    /// the launch row at the bottom. The rarely changed settings are in the Advanced dialog.</summary>
    public sealed class MainForm : Form
    {
        readonly VrSettings _s = VrSettings.Load();
        readonly ToolTip _tips = new ToolTip { AutoPopDelay = 20000, InitialDelay = 400 };

        readonly TextBox _portDir = Box(), _gameDir = Box(), _saveDir = Box();
        readonly Label _portStatus = Status(), _gameStatus = Status(), _saveStatus = Status();

        readonly ComboBox _resolution = Combo("1080p (fastest)", "1440p", "2160p (4K)");
        readonly CheckBox _fps60 = Check("60 FPS patch");
        readonly ComboBox _stereo = Combo("Native (both eyes)", "Mono");
        static readonly string[] FovValues = { "auto", "1.0", "1.2", "1.3", "1.4", "1.5", "1.6", "1.7", "1.8" };
        readonly ComboBox _fov = Combo("Headset's own", "1.0 (game's 50°)", "1.2", "1.3", "1.4", "1.5 (about 70°)", "1.6", "1.7", "1.8");
        readonly ComboBox _fovLev = Combo("Headset's own", "Same as walking");
        readonly CheckBox _motionBlur = Check("Game's motion blur (off recommended)");

        readonly ComboBox _camera = Combo("Head turns view", "Head steers camera");
        readonly NumericUpDown _pivot = Num(0, 1, 0.1, 1);
        readonly NumericUpDown _pivotPitch = Num(0, 1, 0.1, 1);
        readonly CheckBox _headPos = Check("Leaning moves the camera");
        readonly CheckBox _level = Check("Level horizon");

        readonly ComboBox _hud = Combo("In front of game camera", "Fixed in your view");
        readonly NumericUpDown _hudScale = Num(0.5, 1.5, 0.05, 2);
        readonly CheckBox _debugLog = Check("Debug log");

        readonly Label _openxr = new Label { AutoSize = true, Margin = new Padding(3, 6, 3, 0) };
        readonly Button _launch = new Button { Text = "Launch in VR", Height = 46, Dock = DockStyle.Fill, Font = new Font("Segoe UI", 12f, FontStyle.Bold) };

        static TextBox Box() => new TextBox { Dock = DockStyle.Fill, Margin = new Padding(3, 5, 3, 3) };
        static Label Status() => new Label { AutoSize = false, Dock = DockStyle.Fill, AutoEllipsis = true, TextAlign = ContentAlignment.MiddleLeft };
        static CheckBox Check(string text) => new CheckBox { Text = text, AutoSize = true, Anchor = AnchorStyles.Left };
        static ComboBox Combo(params string[] items)
        {
            var c = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
            c.Items.AddRange(items.Cast<object>().ToArray());
            return c;
        }
        static NumericUpDown Num(double min, double max, double step, int decimals) => new NumericUpDown
        {
            Minimum = (decimal)min, Maximum = (decimal)max, Increment = (decimal)step, DecimalPlaces = decimals, Width = 70, Anchor = AnchorStyles.Left,
        };

        public MainForm()
        {
            Text = "Gravity Rush 2 VR";
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.Dpi;
            Font = new Font("Segoe UI", 9f);
            ClientSize = new Size(1200, 520); // the height is fitted to the content on Load (never a scroll bar)
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            var root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, Padding = new Padding(10, 8, 10, 8) };
            root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            Controls.Add(root);

            // folders: label | path | Browse (| Find) | status
            var folders = Group("Folders", 5);
            folders.ColumnStyles.Clear();
            folders.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            folders.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 46));
            folders.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            folders.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            folders.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 54));
            FolderRow(folders, "Gravity Rush 2 port", _portDir, "Select the Gravity Rush 2 PC port folder (it contains 'Play Gravity Rush 2.exe')", null, _portStatus);
            FolderRow(folders, "Game (optional)", _gameDir, "Select your Gravity Rush 2 'Game' folder (it contains eboot.bin)", null, _gameStatus);
            var find = new Button { Text = "Find", AutoSize = true, Margin = new Padding(0, 3, 3, 3) };
            find.Click += (o, e) => FindSaves();
            FolderRow(folders, "Saves (optional)", _saveDir, "Select the folder with your saves (a 'savedata' folder, or the 'user' folder that contains it)", find, _saveStatus);
            root.Controls.Add(folders);

            // three groups side by side
            var groups = new TableLayoutPanel { Dock = DockStyle.Top, AutoSize = true, ColumnCount = 3, Margin = new Padding(0) };
            for (var i = 0; i < 3; ++i) groups.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 33.33f));
            var pic = Group("Picture", 2);
            Row(pic, "Render size per eye", _resolution);
            Row(pic, "Frame rate", _fps60);
            Row(pic, "Stereo", _stereo);
            Row(pic, "Field of view", _fov);
            Row(pic, "FOV while levitating", _fovLev);
            Row(pic, "", _motionBlur);
            var cam = Group("Camera", 2);
            Row(cam, "Camera", _camera);
            Row(cam, "Orbit Kat: turning", _pivot);
            Row(cam, "Orbit Kat: up / down", _pivotPitch);
            Row(cam, "", _headPos);
            Row(cam, "", _level);
            var hud = Group("HUD and log", 2);
            Row(hud, "HUD", _hud);
            Row(hud, "HUD size", _hudScale);
            Row(hud, "", _debugLog);
            var openLogs = new Button { Text = "Open the logs folder", AutoSize = true, Anchor = AnchorStyles.Left };
            openLogs.Click += (o, e) => OpenLogs();
            Row(hud, "", openLogs);
            foreach (var g in new[] { pic, cam, hud }) { g.Dock = DockStyle.Fill; g.Margin = new Padding(0, 0, 8, 8); groups.Controls.Add(g); }
            root.Controls.Add(groups);

            root.Controls.Add(_openxr);
            root.Controls.Add(new Label
            {
                AutoSize = true, MaximumSize = new Size(1180, 0), Margin = new Padding(3, 4, 3, 6), ForeColor = SystemColors.GrayText,
                Text = "Start your headset's OpenXR runtime and connect a gamepad first. Launching copies the VR game executable into the port " +
                       "folder (the original is kept; Restore original puts it back). Recentre: hold L3 + R3, press F8, or use your headset's recentre.",
            });

            var buttons = new TableLayoutPanel { Dock = DockStyle.Top, ColumnCount = 4, AutoSize = true, Margin = new Padding(0) };
            buttons.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            for (var i = 0; i < 3; ++i) buttons.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            var advanced = Big("Advanced...");
            advanced.Click += (o, e) => { Collect(); using (var d = new AdvancedForm(_s)) d.ShowDialog(this); ShowOpenXr(); };
            var restore = Big("Restore original");
            restore.Click += (o, e) => DoRestore();
            var defaults = Big("Defaults");
            defaults.Click += (o, e) => Apply(new VrSettings { PortDir = _portDir.Text, GameDir = _gameDir.Text, SaveDir = _saveDir.Text }, true);
            _launch.Click += (o, e) => DoLaunch();
            buttons.Controls.Add(_launch, 0, 0);
            buttons.Controls.Add(advanced, 1, 0);
            buttons.Controls.Add(restore, 2, 0);
            buttons.Controls.Add(defaults, 3, 0);
            root.Controls.Add(buttons);

            Tips();
            _portDir.TextChanged += (o, e) => UpdateStatus();
            _gameDir.TextChanged += (o, e) => UpdateStatus();
            _saveDir.TextChanged += (o, e) => UpdateStatus();
            _camera.SelectedIndexChanged += (o, e) => UpdateEnabled();
            _hud.SelectedIndexChanged += (o, e) => UpdateEnabled();
            FormClosing += (o, e) => { Collect(); _s.Save(); };
            Load += (o, e) =>
            {
                // fit the height to the content (within the screen): everything visible, Launch included, no scrolling
                var area = Screen.FromControl(this).WorkingArea;
                var width = Math.Min(ClientSize.Width, area.Width - (Width - ClientSize.Width)); // a small screen: narrower (still fits)
                var need = root.GetPreferredSize(new Size(width, 0)).Height;
                var max = area.Height - (Height - ClientSize.Height);
                ClientSize = new Size(width, Math.Min(need, max));
                Location = new Point(area.Left + Math.Max(0, (area.Width - Width) / 2), area.Top + Math.Max(0, (area.Height - Height) / 2));
                MinimumSize = new Size(Math.Min(Width, 1000), Height);
                root.AutoScroll = need > max; // only on a screen too small for the window
            };

            Apply(_s, false);
            ShowOpenXr();
            if (Launcher.PackageProblem() is string p)
            {
                _launch.Enabled = false;
                Shown += (o, e) => MessageBox.Show(this, p, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            else if (Environment.GetCommandLineArgs().Contains("--launch")) // shortcut / test: start right away
            {
                Shown += (o, e) => BeginInvoke(new Action(DoLaunch));
            }
            if (Environment.GetCommandLineArgs().Contains("--restore")) // scripts: restore without asking, then show the result
            {
                Shown += (o, e) => BeginInvoke(new Action(() =>
                {
                    MessageBox.Show(this, Launcher.Restore(_s.PortDir), Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
                    UpdateStatus();
                }));
            }
        }

        void Tips()
        {
            _tips.SetToolTip(_resolution, "The game's render size per eye. 4K needs a strong GPU (an RTX 4090/5090 class card); 1440p for lighter GPUs.");
            _tips.SetToolTip(_fov, "Widens the game camera's own field of view (rendering and culling). 1.5 = about 70 degrees. 'Headset's own' shows the picture 1:1 (most comfortable, heaviest).");
            _tips.SetToolTip(_fovLev, "The game narrows its view while Kat levitates; 'Headset's own' shows your headset's full field of view there.");
            _tips.SetToolTip(_motionBlur, "Off (recommended): with the head camera every head turn is a camera turn, and the game's motion blur smeared the picture.");
            _tips.SetToolTip(_camera, "Head turns the view: your head turns the camera directly and the right stick stays yours. The other mode steers the game's camera through the right stick (older).");
            _tips.SetToolTip(_pivot, "1 = turning your head swings the camera around Kat (she stays in the middle); 0 = the camera turns in place.");
            _tips.SetToolTip(_pivotPitch, "The same for looking up and down (the camera never goes lower than the limit under Kat, see Advanced).");
            _tips.SetToolTip(_level, "Drops the game camera's own up/down angle: the horizon always matches the real one.");
            _tips.SetToolTip(_hud, "In front of the game camera: map markers and the levitation reticle sit on their targets; glance at the gauges. Fixed in your view: the older HUD, shrunk to fit.");
            _tips.SetToolTip(_hudScale, "1 = markers exactly on their targets; bigger = bigger HUD, markers drift outwards.");
            _tips.SetToolTip(_debugLog, "Off (default): a basic log - start-up, warnings, freezes, crashes. On: periodic telemetry too, for bug reports (many small writes while playing).");
            _tips.SetToolTip(_saveDir, "Empty: the saves of the port folder above (its user\\savedata). Set it to play the saves of another copy of the port (its 'user' or 'savedata' folder).");
            _tips.SetToolTip(_gameDir, "Empty: the game folder set in the port's own launcher.");
        }

        static TableLayoutPanel Group(string title, int columns)
        {
            var t = new TableLayoutPanel
            {
                Dock = DockStyle.Top, AutoSize = true, ColumnCount = columns, Padding = new Padding(8, 22, 8, 6), Margin = new Padding(0, 0, 0, 8),
            };
            t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize)); // labels never wrap (a wrapped label doubled its row)
            t.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            for (var i = 2; i < columns; i++) t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            var bold = new Font("Segoe UI", 9f, FontStyle.Bold);
            t.Paint += (o, e) =>
            {
                e.Graphics.DrawRectangle(SystemPens.ControlLight, 0, 8, t.Width - 1, t.Height - 9);
                var size = TextRenderer.MeasureText(title, bold);
                e.Graphics.FillRectangle(SystemBrushes.Control, 6, 0, size.Width, size.Height);
                TextRenderer.DrawText(e.Graphics, title, bold, new Point(6, 0), SystemColors.ControlText);
            };
            return t;
        }

        static void Row(TableLayoutPanel t, string label, Control c)
        {
            var row = t.RowCount;
            t.RowCount = row + 1;
            if (label.Length == 0) // a check box or button alone: the whole width of the group (no truncated text)
            {
                t.Controls.Add(c, 0, row);
                t.SetColumnSpan(c, 2);
                return;
            }
            t.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 6, 6) }, 0, row);
            t.Controls.Add(c, 1, row);
        }

        void FolderRow(TableLayoutPanel t, string label, TextBox box, string description, Button extra, Label status)
        {
            var row = t.RowCount;
            t.RowCount = row + 1;
            t.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 6, 6) }, 0, row);
            t.Controls.Add(box, 1, row);
            var browse = new Button { Text = "Browse...", AutoSize = true, Margin = new Padding(3, 3, 3, 3) };
            browse.Click += (o, e) => BrowseFolder(box, description);
            t.Controls.Add(browse, 2, row);
            if (extra != null) t.Controls.Add(extra, 3, row);
            t.Controls.Add(status, 4, row);
            status.MouseHover += (o, e) => _tips.SetToolTip(status, status.Text);
        }

        static Button Big(string text) => new Button { Text = text, AutoSize = true, Height = 46, MinimumSize = new Size(0, 46), Margin = new Padding(6, 3, 0, 3) };

        void BrowseFolder(TextBox box, string description)
        {
            using (var d = new FolderBrowserDialog { Description = description, ShowNewFolderButton = false })
            {
                var start = Launcher.Resolve(box.Text);
                if (Directory.Exists(start)) d.SelectedPath = start;
                if (d.ShowDialog(this) == DialogResult.OK) box.Text = d.SelectedPath;
            }
        }

        void FindSaves()
        {
            UseWaitCursor = true;
            var found = Launcher.FindSaveFolders(_portDir.Text);
            UseWaitCursor = false;
            if (found.Count == 0)
            {
                MessageBox.Show(this, "No folder with Gravity Rush 2 saves (user\\savedata) was found at the top of the port's drive or of this launcher's drive. Use Browse to pick it.", Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            var menu = new ContextMenuStrip();
            foreach (var f in found)
            {
                var info = Launcher.SaveInfo(Path.Combine(f, "savedata"));
                var item = menu.Items.Add(f + (info.Newest is DateTime t ? "   (last saved " + t.ToString("g", CultureInfo.CurrentCulture) + ")" : ""));
                var path = f;
                item.Click += (o, e) => _saveDir.Text = path;
            }
            var none = menu.Items.Add("(none: the port folder's own saves)");
            none.Click += (o, e) => _saveDir.Text = "";
            menu.Closed += (o, e) => BeginInvoke(new Action(menu.Dispose));
            menu.Show(_saveDir, new Point(0, _saveDir.Height));
        }

        void OpenLogs()
        {
            var port = Launcher.Resolve(_portDir.Text);
            var dir = Launcher.LogsDir(port);
            if (!Directory.Exists(dir)) dir = Directory.Exists(port) ? port : AppDomain.CurrentDomain.BaseDirectory;
            Process.Start(new ProcessStartInfo(dir) { UseShellExecute = true });
        }

        static void Say(Label l, Color c, string text) { l.ForeColor = c; l.Text = text; }

        void UpdateStatus()
        {
            var port = Launcher.Resolve(_portDir.Text);
            if (port.Length == 0) Say(_portStatus, Color.DarkOrange, "Pick the folder of your Gravity Rush 2 PC port installation.");
            else if (Launcher.PortProblem(port) is string p) Say(_portStatus, Color.Firebrick, p);
            else
            {
                var version = Launcher.PortVersion(port) ?? "unknown version";
                var match = version == Launcher.BuiltFor;
                var moved = !string.Equals(port, Launcher.Clean(_portDir.Text), StringComparison.OrdinalIgnoreCase) ? " (found as " + port + ")" : "";
                Say(_portStatus, match ? Color.ForestGreen : Color.DarkOrange, "Port " + version + (match ? "" : " (VR build made for " + Launcher.BuiltFor + ")") +
                    (Launcher.VrInstalled(port) ? ", VR files installed" : ", VR files added at launch") + moved);
            }
            if (Launcher.Clean(_gameDir.Text).Length > 0)
            {
                var g = Launcher.ResolveGameDir(_gameDir.Text);
                Say(_gameStatus, g != null ? Color.ForestGreen : Color.Firebrick, g != null ? "Found eboot.bin" : "No eboot.bin here (nor in a 'Game' subfolder)");
            }
            else
            {
                var g = Launcher.LauncherGameDir();
                Say(_gameStatus, g != null ? SystemColors.GrayText : Color.DarkOrange, g != null ? "Empty: the port launcher's " + g : "The port launcher has no game folder: pick the folder with eboot.bin");
            }
            if (Launcher.Clean(_saveDir.Text).Length > 0)
            {
                var data = Launcher.SaveDataDir(_saveDir.Text);
                if (data == null) Say(_saveStatus, Color.Firebrick, "No 'savedata' folder here");
                else
                {
                    var info = Launcher.SaveInfo(data);
                    Say(_saveStatus, info.Count > 0 ? Color.ForestGreen : Color.DarkOrange, info.Count > 0
                        ? "Saves found" + (info.Newest is DateTime t ? ", last saved " + t.ToString("g", CultureInfo.CurrentCulture) : "")
                        : "No saves yet in " + data);
                }
            }
            else
            {
                Say(_saveStatus, SystemColors.GrayText, "Empty: the port folder's own saves (Find lists other copies)");
            }
        }

        void UpdateEnabled()
        {
            var head = _camera.SelectedIndex == 0;
            _pivot.Enabled = _pivotPitch.Enabled = _headPos.Enabled = _level.Enabled = _hud.Enabled = head;
            _hudScale.Enabled = head && _hud.SelectedIndex == 0;
        }

        void ShowOpenXr()
        {
            var rt = Launcher.ActiveOpenXrRuntime();
            var custom = !string.IsNullOrWhiteSpace(_s.OpenXrRuntimeJson);
            _openxr.ForeColor = rt != null || custom ? Color.ForestGreen : Color.DarkOrange;
            _openxr.Text = custom ? "OpenXR runtime: " + _s.OpenXrRuntimeJson + " (set under Advanced)"
                         : rt != null ? "OpenXR runtime: " + rt
                         : "No active OpenXR runtime registered: make your headset software the active OpenXR runtime, or pick one under Advanced.";
        }

        static decimal Clamp(double v, NumericUpDown n) => Math.Min(n.Maximum, Math.Max(n.Minimum, (decimal)v));

        void Apply(VrSettings s, bool defaults)
        {
            _portDir.Text = s.PortDir ?? "";
            _gameDir.Text = s.GameDir ?? "";
            _saveDir.Text = s.SaveDir ?? "";
            _resolution.SelectedIndex = s.Resolution == "1080" ? 0 : s.Resolution == "1440" ? 1 : 2;
            _fps60.Checked = s.Fps60;
            _stereo.SelectedIndex = s.Stereo == "mono" ? 1 : 0;
            var fov = Array.FindIndex(FovValues, v => v == s.FovScale ||
                                                      (double.TryParse(s.FovScale, NumberStyles.Float, CultureInfo.InvariantCulture, out var a) &&
                                                       double.TryParse(v, NumberStyles.Float, CultureInfo.InvariantCulture, out var b) && Math.Abs(a - b) < 0.01));
            _fov.SelectedIndex = fov >= 0 ? fov : 5;
            _fovLev.SelectedIndex = s.FovScaleLevitate == "same" ? 1 : 0;
            _motionBlur.Checked = s.MotionBlur;
            _camera.SelectedIndex = s.CameraMode == "stick" ? 1 : 0;
            _pivot.Value = Clamp(s.HeadPivot, _pivot);
            _pivotPitch.Value = Clamp(s.HeadPivotPitch, _pivotPitch);
            _headPos.Checked = s.HeadPosition;
            _level.Checked = s.HeadLevel;
            _hud.SelectedIndex = s.Hud == "screen" ? 1 : 0;
            _hudScale.Value = Clamp(s.HudScale, _hudScale);
            _debugLog.Checked = s.DebugLog;
            if (defaults) AdvancedForm.CopyAdvanced(s, _s); // Defaults resets the advanced settings too
            UpdateStatus();
            UpdateEnabled();
        }

        void Collect()
        {
            _s.PortDir = Launcher.Clean(_portDir.Text);
            _s.GameDir = Launcher.Clean(_gameDir.Text).Length == 0 ? null : Launcher.Clean(_gameDir.Text);
            _s.SaveDir = Launcher.Clean(_saveDir.Text).Length == 0 ? null : Launcher.Clean(_saveDir.Text);
            _s.Resolution = _resolution.SelectedIndex == 0 ? "1080" : _resolution.SelectedIndex == 1 ? "1440" : "2160";
            _s.Fps60 = _fps60.Checked;
            _s.Stereo = _stereo.SelectedIndex == 1 ? "mono" : "native";
            _s.FovScale = FovValues[Math.Max(0, _fov.SelectedIndex)];
            _s.FovScaleLevitate = _fovLev.SelectedIndex == 1 ? "same" : "auto";
            _s.MotionBlur = _motionBlur.Checked;
            _s.CameraMode = _camera.SelectedIndex == 1 ? "stick" : "head";
            _s.HeadPivot = (double)_pivot.Value;
            _s.HeadPivotPitch = (double)_pivotPitch.Value;
            _s.HeadPosition = _headPos.Checked;
            _s.HeadLevel = _level.Checked;
            _s.Hud = _hud.SelectedIndex == 1 ? "screen" : "world";
            _s.HudScale = (double)_hudScale.Value;
            _s.DebugLog = _debugLog.Checked;
        }

        void DoLaunch()
        {
            Collect();
            _s.Save();
            var port = Launcher.Resolve(_s.PortDir);
            var version = Launcher.PortVersion(port);
            if (Launcher.PortProblem(port) == null && version != Launcher.BuiltFor)
            {
                var ask = MessageBox.Show(this,
                    "This VR build was made for port version " + Launcher.BuiltFor + "; your port folder is " + (version ?? "of an unknown version") +
                    ". The VR game executable needs the port's own libraries of that version and may not start. Launch anyway?",
                    Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning);
                Launcher.Note("port version " + (version ?? "unknown") + " is not " + Launcher.BuiltFor + ": " + ask);
                if (ask != DialogResult.Yes) return;
            }
            if (Launcher.ActiveOpenXrRuntime() == null && string.IsNullOrWhiteSpace(_s.OpenXrRuntimeJson))
            {
                Launcher.Note("no OpenXR runtime registered: asking");
                var ask = MessageBox.Show(this, "No OpenXR runtime is registered, so the game cannot start in VR. Launch anyway?", Text,
                                          MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                if (ask != DialogResult.Yes) return;
            }
            UseWaitCursor = true;
            _launch.Enabled = false;
            string error;
            try { error = Launcher.Launch(_s); }
            finally { UseWaitCursor = false; _launch.Enabled = true; }
            UpdateStatus();
            if (error != null) MessageBox.Show(this, error, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            else Text = "Gravity Rush 2 VR - launched";
        }

        void DoRestore()
        {
            Collect();
            var ask = MessageBox.Show(this, "Put the port's original game executable back and remove the mods this launcher added?", Text,
                                      MessageBoxButtons.YesNo, MessageBoxIcon.Question);
            if (ask != DialogResult.Yes) return;
            MessageBox.Show(this, Launcher.Restore(_s.PortDir), Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
            UpdateStatus();
        }
    }
}
