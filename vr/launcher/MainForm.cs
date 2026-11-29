using System;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows.Forms;

namespace GR2VR
{
    public sealed class MainForm : Form
    {
        readonly VrSettings _s = VrSettings.Load();

        readonly TextBox _portDir = new TextBox { Dock = DockStyle.Fill };
        readonly Label _portStatus = new Label { AutoSize = true, MaximumSize = new Size(440, 0) };
        readonly TextBox _gameDir = new TextBox { Dock = DockStyle.Fill };
        readonly Label _gameStatus = new Label { AutoSize = true, MaximumSize = new Size(440, 0) };

        readonly ComboBox _resolution = Combo("1080p - the game's own, fastest", "1440p", "2160p (4K) - strong GPU needed");
        readonly CheckBox _fps60 = Check("60 FPS patch (recommended)");
        readonly ComboBox _stereo = Combo("Native stereo (recommended)", "Mono - one image for both eyes");
        static readonly string[] FovValues = { "auto", "1.0", "1.2", "1.3", "1.4", "1.5", "1.6", "1.7", "1.8" };
        readonly ComboBox _fov = Combo("Your headset's own (heaviest)", "1.0 - the game's own (50 degrees)", "1.2", "1.3", "1.4",
                                       "1.5 - about 70 degrees (recommended)", "1.6", "1.7", "1.8");
        readonly ComboBox _fovLev = Combo("Your headset's own (recommended)", "Same as walking");
        readonly CheckBox _motionBlur = Check("The game's motion blur (off recommended: it smears the picture when you turn your head)");

        readonly ComboBox _camera = Combo("Your head turns the view (recommended)", "Your head steers the game's camera (older mode)");
        readonly NumericUpDown _pivot = Num(0, 1, 0.1, 1);
        readonly NumericUpDown _pivotPitch = Num(0, 1, 0.1, 1);
        readonly CheckBox _headPos = Check("Leaning moves the camera");
        readonly CheckBox _level = Check("Keep the horizon level (ignore the game camera's up/down angle)");

        readonly ComboBox _hud = Combo("In front of the game's camera: markers and aim on target (recommended)",
                                       "Fixed in your view, shrunk to fit (markers follow your head)");
        readonly NumericUpDown _hudScale = Num(0.5, 1.5, 0.05, 2);

        readonly CheckBox _log = Check("Detailed VR log (for bug reports; the game always writes its own log)");

        // advanced
        readonly ComboBox _eyeHeight = Combo("The render's own", "1080", "1440", "2160");
        readonly CheckBox _ipdAuto = Check("from the headset");
        readonly NumericUpDown _ipd = Num(0.040, 0.090, 0.001, 3);
        readonly NumericUpDown _scale = Num(0.2, 5, 0.1, 1);
        readonly NumericUpDown _zoomFill = Num(0, 1, 0.1, 1);
        readonly NumericUpDown _minElev = Num(-60, 30, 1, 0);
        readonly CheckBox _fovLock = Check("Hold the rendered field of view constant (recommended)");
        readonly TextBox _uiShaders = new TextBox { Dock = DockStyle.Fill };
        readonly NumericUpDown _followSpeed = Num(0.3, 3, 0.1, 1);
        readonly CheckBox _katUp = Check("Turn about Kat's own up after a gravity shift");
        readonly TextBox _runtimeJson = new TextBox { Dock = DockStyle.Fill };

        readonly Label _openxr = new Label { AutoSize = true, MaximumSize = new Size(680, 0) };
        readonly Button _launch = new Button { Text = "Launch in VR", Height = 44, Dock = DockStyle.Fill, Font = new Font("Segoe UI", 12f, FontStyle.Bold) };

        static ComboBox Combo(params string[] items)
        {
            var c = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
            c.Items.AddRange(items.Cast<object>().ToArray());
            return c;
        }

        static CheckBox Check(string text) => new CheckBox { Text = text, AutoSize = true };

        static NumericUpDown Num(double min, double max, double step, int decimals) => new NumericUpDown
        {
            Minimum = (decimal)min, Maximum = (decimal)max, Increment = (decimal)step, DecimalPlaces = decimals, Width = 90,
        };

        public MainForm()
        {
            Text = "Gravity Rush 2 VR";
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.Dpi;
            Font = new Font("Segoe UI", 9f);
            ClientSize = new Size(760, Math.Min(820, Screen.PrimaryScreen.WorkingArea.Height - 80));
            MinimumSize = new Size(680, 600);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            var root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, Padding = new Padding(12), AutoScroll = true };
            root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            Controls.Add(root);

            var folders = Group("Folders", 3);
            Row(folders, "Gravity Rush 2 PC port", _portDir, BrowseButton(() => BrowseFolder(_portDir, "Select the Gravity Rush 2 PC port folder (it contains 'Play Gravity Rush 2.exe')")));
            Row(folders, "", _portStatus);
            Row(folders, "Game folder (optional)", _gameDir, BrowseButton(() => BrowseFolder(_gameDir, "Select your Gravity Rush 2 'Game' folder (it contains eboot.bin)")));
            Row(folders, "", _gameStatus);
            root.Controls.Add(folders);

            var pic = Group("Picture", 2);
            Row(pic, "Render size per eye", _resolution);
            Row(pic, "Frame rate", _fps60);
            Row(pic, "Stereo", _stereo);
            Row(pic, "Field of view (game camera)", _fov);
            Row(pic, "Field of view while levitating", _fovLev);
            Row(pic, "", _motionBlur);
            root.Controls.Add(pic);

            var cam = Group("Camera", 2);
            Row(cam, "Camera", _camera);
            Row(cam, "Turning: orbit around Kat (0-1)", _pivot);
            Row(cam, "Looking up/down: orbit (0-1)", _pivotPitch);
            Row(cam, "", _headPos);
            Row(cam, "", _level);
            root.Controls.Add(cam);

            var hud = Group("HUD", 2);
            Row(hud, "HUD", _hud);
            Row(hud, "HUD size (1 = markers exact)", _hudScale);
            root.Controls.Add(hud);

            var logs = Group("Logs", 2);
            var openLogs = new Button { Text = "Open the logs folder", AutoSize = true };
            openLogs.Click += (o, e) => OpenLogs();
            Row(logs, "", _log);
            Row(logs, "", openLogs);
            root.Controls.Add(logs);

            var adv = Group("Advanced", 3);
            Row(adv, "Headset image height", _eyeHeight);
            Row(adv, "Eye distance (m)", Flow(_ipdAuto, _ipd));
            Row(adv, "World scale (game units per metre)", _scale);
            Row(adv, "Zoom: 0 = whole picture, 1 = fill", _zoomFill);
            Row(adv, "Lowest orbit under Kat (degrees)", _minElev);
            Row(adv, "", _fovLock);
            Row(adv, "HUD vertex shaders", _uiShaders);
            Row(adv, "Older mode: follow speed", _followSpeed);
            Row(adv, "", _katUp);
            Row(adv, "OpenXR runtime (empty = system)", _runtimeJson, BrowseButton(BrowseRuntime));
            adv.Visible = false;
            var advToggle = new CheckBox { Text = "Show advanced settings", AutoSize = true, Margin = new Padding(0, 0, 0, 8) };
            advToggle.CheckedChanged += (o, e) => adv.Visible = advToggle.Checked;
            root.Controls.Add(advToggle);
            root.Controls.Add(adv);

            root.Controls.Add(_openxr);
            root.Controls.Add(new Label
            {
                AutoSize = true, MaximumSize = new Size(700, 0), Padding = new Padding(0, 6, 0, 8),
                Text = "Start your headset's OpenXR runtime (SteamVR, Meta Link / Air Link, Virtual Desktop...) and connect a gamepad first. " +
                       "Launching copies the VR game executable into the port folder (the original is kept; 'Restore original' puts it back). " +
                       "Recentre: hold L3 + R3 (both sticks pressed) for a second, press F8, or use your headset's own recentre. " +
                       "The first VR start compiles shaders: expect a minute of stutter.",
            });

            var buttons = new TableLayoutPanel { Dock = DockStyle.Top, ColumnCount = 3, AutoSize = true };
            buttons.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            buttons.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            buttons.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            _launch.Click += (o, e) => DoLaunch();
            var restore = new Button { Text = "Restore original", AutoSize = true, Height = 44 };
            restore.Click += (o, e) => DoRestore();
            var defaults = new Button { Text = "Defaults", AutoSize = true, Height = 44 };
            defaults.Click += (o, e) => Apply(new VrSettings { PortDir = _portDir.Text, GameDir = _gameDir.Text });
            buttons.Controls.Add(_launch, 0, 0);
            buttons.Controls.Add(restore, 1, 0);
            buttons.Controls.Add(defaults, 2, 0);
            root.Controls.Add(buttons);

            _ipdAuto.CheckedChanged += (o, e) => _ipd.Enabled = !_ipdAuto.Checked;
            _portDir.TextChanged += (o, e) => UpdateStatus();
            _gameDir.TextChanged += (o, e) => UpdateStatus();
            _camera.SelectedIndexChanged += (o, e) => UpdateEnabled();
            _hud.SelectedIndexChanged += (o, e) => UpdateEnabled();
            FormClosing += (o, e) => { Collect(); _s.Save(); };

            Apply(_s);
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

        static TableLayoutPanel Group(string title, int columns)
        {
            var t = new TableLayoutPanel
            {
                Dock = DockStyle.Top, AutoSize = true, ColumnCount = columns, Padding = new Padding(8, 20, 8, 8),
                Margin = new Padding(0, 0, 0, 10),
            };
            t.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 250));
            t.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            for (var i = 2; i < columns; i++) t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            var bold = new Font("Segoe UI", 9f, FontStyle.Bold);
            t.Paint += (o, e) => TextRenderer.DrawText(e.Graphics, title, bold, new Point(4, 2), SystemColors.ControlText);
            return t;
        }

        static void Row(TableLayoutPanel t, string label, Control c, Control extra = null)
        {
            var row = t.RowCount;
            t.RowCount = row + 1;
            t.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 8, 6) }, 0, row);
            t.Controls.Add(c, 1, row);
            if (c is NumericUpDown || c is CheckBox || c is Button || c is Label) c.Anchor = AnchorStyles.Left;
            if (extra != null) t.Controls.Add(extra, 2, row);
        }

        static FlowLayoutPanel Flow(params Control[] cs)
        {
            var f = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Anchor = AnchorStyles.Left };
            foreach (var c in cs) { c.Margin = new Padding(0, 0, 12, 0); f.Controls.Add(c); }
            return f;
        }

        static Button BrowseButton(Action onClick)
        {
            var b = new Button { Text = "Browse...", AutoSize = true };
            b.Click += (o, e) => onClick();
            return b;
        }

        void BrowseFolder(TextBox box, string description)
        {
            using (var d = new FolderBrowserDialog { Description = description, ShowNewFolderButton = false })
            {
                if (Directory.Exists(Launcher.Clean(box.Text))) d.SelectedPath = Launcher.Clean(box.Text);
                if (d.ShowDialog(this) == DialogResult.OK) box.Text = d.SelectedPath;
            }
        }

        void BrowseRuntime()
        {
            using (var d = new OpenFileDialog { Filter = "OpenXR runtime manifest (*.json)|*.json", Title = "OpenXR runtime manifest" })
                if (d.ShowDialog(this) == DialogResult.OK) _runtimeJson.Text = d.FileName;
        }

        void OpenLogs()
        {
            var port = Launcher.Clean(_portDir.Text);
            var dir = Launcher.LogsDir(port);
            if (!Directory.Exists(dir)) dir = Directory.Exists(port) ? port : AppDomain.CurrentDomain.BaseDirectory;
            Process.Start(new ProcessStartInfo(dir) { UseShellExecute = true });
        }

        void UpdateStatus()
        {
            var port = Launcher.Clean(_portDir.Text);
            if (port.Length == 0)
            {
                _portStatus.ForeColor = Color.DarkOrange;
                _portStatus.Text = "Pick the folder of your Gravity Rush 2 PC port installation.";
            }
            else if (Launcher.PortProblem(port) is string p)
            {
                _portStatus.ForeColor = Color.Firebrick;
                _portStatus.Text = p;
            }
            else
            {
                var version = Launcher.PortVersion(port) ?? "unknown version";
                var match = version == Launcher.BuiltFor;
                _portStatus.ForeColor = match ? Color.ForestGreen : Color.DarkOrange;
                _portStatus.Text = "Port " + version + (match ? "" : " (this VR build was made for " + Launcher.BuiltFor + ")") +
                                   (Launcher.VrInstalled(port) ? " - VR files installed" : " - VR files are added at launch");
            }
            var custom = Launcher.Clean(_gameDir.Text);
            if (custom.Length > 0)
            {
                var g = Launcher.ResolveGameDir(custom);
                _gameStatus.ForeColor = g != null ? Color.ForestGreen : Color.Firebrick;
                _gameStatus.Text = g != null ? "Found eboot.bin" : "No eboot.bin here (nor in a 'Game' subfolder)";
            }
            else
            {
                var g = Launcher.LauncherGameDir();
                _gameStatus.ForeColor = g != null ? SystemColors.GrayText : Color.DarkOrange;
                _gameStatus.Text = g != null ? "Empty: the port launcher's game folder is used (" + g + ")"
                                             : "The port launcher has no game folder set: pick the folder with eboot.bin";
            }
        }

        void UpdateEnabled()
        {
            var head = _camera.SelectedIndex == 0;
            _pivot.Enabled = _pivotPitch.Enabled = _headPos.Enabled = _level.Enabled = _hud.Enabled = head;
            _hudScale.Enabled = head && _hud.SelectedIndex == 0;
            _followSpeed.Enabled = _katUp.Enabled = !head;
        }

        void ShowOpenXr()
        {
            var rt = Launcher.ActiveOpenXrRuntime();
            _openxr.ForeColor = rt != null ? Color.ForestGreen : Color.DarkOrange;
            _openxr.Text = rt != null ? "OpenXR runtime: " + rt
                                      : "No active OpenXR runtime registered: make your headset software the active OpenXR runtime, or pick one under Advanced.";
        }

        static decimal Clamp(double v, NumericUpDown n) => Math.Min(n.Maximum, Math.Max(n.Minimum, (decimal)v));

        void Apply(VrSettings s)
        {
            _portDir.Text = s.PortDir ?? "";
            _gameDir.Text = s.GameDir ?? "";
            _resolution.SelectedIndex = s.Resolution == "1080" ? 0 : s.Resolution == "1440" ? 1 : 2;
            _fps60.Checked = s.Fps60;
            _stereo.SelectedIndex = s.Stereo == "mono" ? 1 : 0;
            var fov = Array.FindIndex(FovValues, v => v == s.FovScale ||
                                                      (double.TryParse(s.FovScale, NumberStyles.Float, CultureInfo.InvariantCulture, out var a) &&
                                                       double.TryParse(v, NumberStyles.Float, CultureInfo.InvariantCulture, out var b) && Math.Abs(a - b) < 0.01));
            _fov.SelectedIndex = fov >= 0 ? fov : 5;
            _fovLev.SelectedIndex = s.FovScaleLevitate == "same" ? 1 : 0;
            _camera.SelectedIndex = s.CameraMode == "stick" ? 1 : 0;
            _pivot.Value = Clamp(s.HeadPivot, _pivot);
            _pivotPitch.Value = Clamp(s.HeadPivotPitch, _pivotPitch);
            _headPos.Checked = s.HeadPosition;
            _level.Checked = s.HeadLevel;
            _hud.SelectedIndex = s.Hud == "screen" ? 1 : 0;
            _hudScale.Value = Clamp(s.HudScale, _hudScale);
            _log.Checked = s.DetailedLog;
            _motionBlur.Checked = s.MotionBlur;
            _eyeHeight.SelectedIndex = s.EyeHeight == 1080 ? 1 : s.EyeHeight == 1440 ? 2 : s.EyeHeight == 2160 ? 3 : 0;
            _ipdAuto.Checked = s.IpdMeters == null;
            _ipd.Value = Clamp(s.IpdMeters ?? 0.064, _ipd);
            _ipd.Enabled = !_ipdAuto.Checked;
            _scale.Value = Clamp(s.WorldScale, _scale);
            _zoomFill.Value = Clamp(s.ZoomFill, _zoomFill);
            _minElev.Value = Clamp(s.HeadMinElevation, _minElev);
            _fovLock.Checked = s.FovLock;
            _uiShaders.Text = s.UiVertexShaders;
            _followSpeed.Value = Clamp(s.FollowSpeed, _followSpeed);
            _katUp.Checked = s.FollowKatUp;
            _runtimeJson.Text = s.OpenXrRuntimeJson ?? "";
            UpdateStatus();
            UpdateEnabled();
        }

        void Collect()
        {
            _s.PortDir = Launcher.Clean(_portDir.Text);
            _s.GameDir = Launcher.Clean(_gameDir.Text).Length == 0 ? null : Launcher.Clean(_gameDir.Text);
            _s.Resolution = _resolution.SelectedIndex == 0 ? "1080" : _resolution.SelectedIndex == 1 ? "1440" : "2160";
            _s.Fps60 = _fps60.Checked;
            _s.Stereo = _stereo.SelectedIndex == 1 ? "mono" : "native";
            _s.FovScale = FovValues[Math.Max(0, _fov.SelectedIndex)];
            _s.FovScaleLevitate = _fovLev.SelectedIndex == 1 ? "same" : "auto";
            _s.CameraMode = _camera.SelectedIndex == 1 ? "stick" : "head";
            _s.HeadPivot = (double)_pivot.Value;
            _s.HeadPivotPitch = (double)_pivotPitch.Value;
            _s.HeadPosition = _headPos.Checked;
            _s.HeadLevel = _level.Checked;
            _s.Hud = _hud.SelectedIndex == 1 ? "screen" : "world";
            _s.HudScale = (double)_hudScale.Value;
            _s.DetailedLog = _log.Checked;
            _s.MotionBlur = _motionBlur.Checked;
            _s.EyeHeight = _eyeHeight.SelectedIndex == 1 ? 1080 : _eyeHeight.SelectedIndex == 2 ? 1440 : _eyeHeight.SelectedIndex == 3 ? (int?)2160 : null;
            _s.IpdMeters = _ipdAuto.Checked ? null : (double?)(double)_ipd.Value;
            _s.WorldScale = (double)_scale.Value;
            _s.ZoomFill = (double)_zoomFill.Value;
            _s.HeadMinElevation = (double)_minElev.Value;
            _s.FovLock = _fovLock.Checked;
            _s.UiVertexShaders = string.IsNullOrWhiteSpace(_uiShaders.Text) ? new VrSettings().UiVertexShaders : _uiShaders.Text.Trim();
            _s.FollowSpeed = (double)_followSpeed.Value;
            _s.FollowKatUp = _katUp.Checked;
            _s.OpenXrRuntimeJson = string.IsNullOrWhiteSpace(_runtimeJson.Text) ? null : Launcher.Clean(_runtimeJson.Text);
        }

        void DoLaunch()
        {
            Collect();
            _s.Save();
            var version = Launcher.PortVersion(_s.PortDir);
            if (Launcher.PortProblem(_s.PortDir) == null && version != Launcher.BuiltFor)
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
