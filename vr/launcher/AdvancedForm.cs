using System;
using System.Drawing;
using System.Linq;
using System.Windows.Forms;

namespace GR2VR
{
    /// <summary>The rarely changed settings, in their own dialog so the main window fits without scrolling.</summary>
    public sealed class AdvancedForm : Form
    {
        readonly VrSettings _s;
        readonly ComboBox _eyeHeight = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 200 };
        readonly CheckBox _ipdAuto = new CheckBox { Text = "from the headset", AutoSize = true };
        readonly NumericUpDown _ipd = Num(0.040, 0.090, 0.001, 3);
        readonly NumericUpDown _scale = Num(0.2, 5, 0.1, 1);
        readonly NumericUpDown _zoomFill = Num(0, 1, 0.1, 1);
        readonly NumericUpDown _minElev = Num(-60, 30, 1, 0);
        readonly CheckBox _fovLock = new CheckBox { Text = "Hold the rendered field of view constant (recommended)", AutoSize = true };
        readonly CheckBox _uiAuto = new CheckBox { Text = "auto (fit the view)", AutoSize = true };
        readonly NumericUpDown _uiScale = Num(0.2, 1, 0.05, 2);
        readonly TextBox _uiShaders = new TextBox { Width = 360 };
        readonly NumericUpDown _followSpeed = Num(0.3, 3, 0.1, 1);
        readonly CheckBox _katUp = new CheckBox { Text = "Turn about Kat's own up after a gravity shift", AutoSize = true };
        readonly TextBox _runtimeJson = new TextBox { Width = 360 };

        static NumericUpDown Num(double min, double max, double step, int decimals) => new NumericUpDown
        {
            Minimum = (decimal)min, Maximum = (decimal)max, Increment = (decimal)step, DecimalPlaces = decimals, Width = 80,
        };

        public AdvancedForm(VrSettings s)
        {
            _s = s;
            Text = "Advanced settings";
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = MinimizeBox = false;
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.CenterParent;
            AutoScaleMode = AutoScaleMode.Dpi;
            Font = new Font("Segoe UI", 9f);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            var t = new TableLayoutPanel { AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, ColumnCount = 2, Padding = new Padding(12), Location = Point.Empty };
            t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            _eyeHeight.Items.AddRange(new object[] { "The render's own", "1080", "1440", "2160" });
            Row(t, "Headset image height", _eyeHeight);
            Row(t, "Eye distance (m)", Flow(_ipdAuto, _ipd));
            Row(t, "World scale (game units per metre)", _scale);
            Row(t, "Zoom: 0 = whole picture, 1 = fill", _zoomFill);
            Row(t, "Lowest orbit under Kat (degrees)", _minElev);
            Row(t, "", _fovLock);
            Row(t, "HUD size, 'fixed in view' mode", Flow(_uiAuto, _uiScale));
            Row(t, "HUD vertex shaders", _uiShaders);
            Row(t, "Older camera mode: follow speed", _followSpeed);
            Row(t, "", _katUp);
            var browse = new Button { Text = "...", AutoSize = true };
            browse.Click += (o, e) =>
            {
                using (var d = new OpenFileDialog { Filter = "OpenXR runtime manifest (*.json)|*.json", Title = "OpenXR runtime manifest" })
                    if (d.ShowDialog(this) == DialogResult.OK) _runtimeJson.Text = d.FileName;
            };
            Row(t, "OpenXR runtime (empty = system)", Flow(_runtimeJson, browse));

            var ok = new Button { Text = "OK", DialogResult = DialogResult.OK, AutoSize = true, MinimumSize = new Size(90, 30) };
            var cancel = new Button { Text = "Cancel", DialogResult = DialogResult.Cancel, AutoSize = true, MinimumSize = new Size(90, 30) };
            var buttons = new FlowLayoutPanel { FlowDirection = FlowDirection.RightToLeft, AutoSize = true, Anchor = AnchorStyles.Right, Margin = new Padding(0, 10, 0, 4) };
            buttons.Controls.Add(cancel);
            buttons.Controls.Add(ok);
            t.Controls.Add(buttons, 0, t.RowCount);
            t.SetColumnSpan(buttons, 2);
            Controls.Add(t);
            AcceptButton = ok;
            CancelButton = cancel;

            _ipdAuto.CheckedChanged += (o, e) => _ipd.Enabled = !_ipdAuto.Checked;
            _uiAuto.CheckedChanged += (o, e) => _uiScale.Enabled = !_uiAuto.Checked;
            Load += (o, e) =>
            {
                Show(_s);
                var need = t.GetPreferredSize(Size.Empty);
                ClientSize = new Size(need.Width, need.Height + 12); // the content and a margin: OK / Cancel always visible
            };
            FormClosing += (o, e) => { if (DialogResult == DialogResult.OK) Collect(); };
        }

        static void Row(TableLayoutPanel t, string label, Control c)
        {
            var row = t.RowCount;
            t.RowCount = row + 1;
            t.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 6, 12, 6) }, 0, row);
            c.Anchor = AnchorStyles.Left;
            t.Controls.Add(c, 1, row);
        }

        static FlowLayoutPanel Flow(params Control[] cs)
        {
            var f = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0) };
            foreach (var c in cs) { c.Margin = new Padding(0, 3, 10, 3); f.Controls.Add(c); }
            return f;
        }

        static decimal Clamp(double v, NumericUpDown n) => Math.Min(n.Maximum, Math.Max(n.Minimum, (decimal)v));

        void Show(VrSettings s)
        {
            _eyeHeight.SelectedIndex = s.EyeHeight == 1080 ? 1 : s.EyeHeight == 1440 ? 2 : s.EyeHeight == 2160 ? 3 : 0;
            _ipdAuto.Checked = s.IpdMeters == null;
            _ipd.Value = Clamp(s.IpdMeters ?? 0.064, _ipd);
            _ipd.Enabled = !_ipdAuto.Checked;
            _scale.Value = Clamp(s.WorldScale, _scale);
            _zoomFill.Value = Clamp(s.ZoomFill, _zoomFill);
            _minElev.Value = Clamp(s.HeadMinElevation, _minElev);
            _fovLock.Checked = s.FovLock;
            var auto = !double.TryParse(s.UiScale, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var ui);
            _uiAuto.Checked = auto;
            _uiScale.Value = Clamp(auto ? 0.8 : ui, _uiScale);
            _uiScale.Enabled = !auto;
            _uiShaders.Text = s.UiVertexShaders;
            _followSpeed.Value = Clamp(s.FollowSpeed, _followSpeed);
            _katUp.Checked = s.FollowKatUp;
            _runtimeJson.Text = s.OpenXrRuntimeJson ?? "";
        }

        void Collect()
        {
            _s.EyeHeight = _eyeHeight.SelectedIndex == 1 ? 1080 : _eyeHeight.SelectedIndex == 2 ? 1440 : _eyeHeight.SelectedIndex == 3 ? (int?)2160 : null;
            _s.IpdMeters = _ipdAuto.Checked ? null : (double?)(double)_ipd.Value;
            _s.WorldScale = (double)_scale.Value;
            _s.ZoomFill = (double)_zoomFill.Value;
            _s.HeadMinElevation = (double)_minElev.Value;
            _s.FovLock = _fovLock.Checked;
            _s.UiScale = _uiAuto.Checked ? "auto" : ((double)_uiScale.Value).ToString(System.Globalization.CultureInfo.InvariantCulture);
            _s.UiVertexShaders = string.IsNullOrWhiteSpace(_uiShaders.Text) ? new VrSettings().UiVertexShaders : _uiShaders.Text.Trim();
            _s.FollowSpeed = (double)_followSpeed.Value;
            _s.FollowKatUp = _katUp.Checked;
            _s.OpenXrRuntimeJson = string.IsNullOrWhiteSpace(_runtimeJson.Text) ? null : Launcher.Clean(_runtimeJson.Text);
        }

        /// <summary>Defaults: the advanced fields of `from` into `to`.</summary>
        public static void CopyAdvanced(VrSettings from, VrSettings to)
        {
            to.EyeHeight = from.EyeHeight;
            to.IpdMeters = from.IpdMeters;
            to.WorldScale = from.WorldScale;
            to.ZoomFill = from.ZoomFill;
            to.HeadMinElevation = from.HeadMinElevation;
            to.FovLock = from.FovLock;
            to.UiScale = from.UiScale;
            to.UiMargin = from.UiMargin;
            to.UiVertexShaders = from.UiVertexShaders;
            to.FollowSpeed = from.FollowSpeed;
            to.FollowKatUp = from.FollowKatUp;
            to.OpenXrRuntimeJson = from.OpenXrRuntimeJson;
        }
    }
}
