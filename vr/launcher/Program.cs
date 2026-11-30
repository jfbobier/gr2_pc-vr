using System;
using System.Drawing;
using System.IO;
using System.Windows.Forms;

namespace GR2VR
{
    static class Program
    {
        [STAThread]
        static void Main(string[] args)
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (args.Length == 2 && args[0] == "--snapshot") // development: the window drawn off-screen into a PNG (layout check)
            {
                Snapshot(new MainForm(), args[1]);
                Snapshot(new AdvancedForm(VrSettings.Load()), Path.ChangeExtension(args[1], ".advanced.png"));
                return;
            }
            Application.Run(new MainForm());
        }

        static void Snapshot(Form f, string path)
        {
            f.StartPosition = FormStartPosition.Manual;
            f.Location = new Point(-4000, -4000);
            f.ShowInTaskbar = false;
            f.Show();
            Application.DoEvents();
            var need = f.Controls.Count > 0 ? f.Controls[0].GetPreferredSize(new Size(f.ClientSize.Width, 0)) : Size.Empty;
            using (var b = new Bitmap(f.Width, f.Height))
            {
                f.DrawToBitmap(b, new Rectangle(0, 0, f.Width, f.Height));
                b.Save(path);
            }
            File.WriteAllText(path + ".txt", "window " + f.Width + "x" + f.Height + ", client " + f.ClientSize.Width + "x" + f.ClientSize.Height +
                ", content needs " + need.Width + "x" + need.Height + ", dpi " + f.DeviceDpi + ", screen work area " + Screen.PrimaryScreen.WorkingArea.Size + "\r\n");
            f.Close();
        }
    }
}
