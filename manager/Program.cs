using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace Sdmod
{
    internal static class Program
    {
        [STAThread]
        static int Main(string[] args)
        {
            if (args.Length > 0)
            {
                try
                {
                    if ((args.Length == 2 || args.Length == 3) && args[0] == "--detect")
                    {
                        var build = Files.Build(Files.GameFrom(args[1]));
                        Console.WriteLine(build);
                        return args.Length == 3 ? (build == args[2] ? 0 : 2) : (build == "Unsupported build" ? 2 : 0);
                    }
                    if (args.Length == 2 && args[0] == "--install")
                    {
                        using (var payload = Files.EmbeddedPayload())
                        {
                            if (payload == null) throw new InvalidOperationException("Run the setup executable to install.");
                            var game = Files.GameFrom(args[1]);
                            Files.Install(game, payload);
                        }
                        return 0;
                    }
                    if (args.Length == 2 && args[0] == "--uninstall")
                    {
                        Files.Uninstall(Files.GameFrom(args[1]));
                        return 0;
                    }
                    if (args.Length == 3 && args[0] == "--import")
                    {
                        Files.CopyMod(Files.GameFrom(args[1]), args[2], File.Exists(args[2]));
                        return 0;
                    }
                    if (args.Length == 4 && args[0] == "--package")
                    {
                        Files.Package(Files.GameFrom(args[1]), args[2], args[3]);
                        return 0;
                    }
                    if (args.Length == 3 && new[] {"--enable","--disable","--remove"}.Contains(args[0]))
                    {
                        string game = Files.GameFrom(args[1]);
                        var mod = Files.Mods(game).Single(m => string.Equals(m.Id, args[2], StringComparison.OrdinalIgnoreCase));
                        bool remove = args[0] == "--remove";
                        if (remove || mod.Enabled != (args[0] == "--enable")) Files.MoveMod(game, mod, remove);
                        return 0;
                    }
                    throw new ArgumentException("Unknown command or arguments.");
                }
                catch (Exception e)
                {
                    Console.Error.WriteLine(e.Message);
                    return 1;
                }
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            using (var payload = Files.EmbeddedPayload())
                Application.Run(new ManagerWindow(payload != null));
            return 0;
        }

        internal static void TryShortcut(string game)
        {
            try
            {
                string app = Path.Combine(Files.Root(game), Files.ManagerExe);
                string programs = Environment.GetFolderPath(Environment.SpecialFolder.Programs);
                Type shell = Type.GetTypeFromProgID("WScript.Shell");
                if (shell == null || string.IsNullOrEmpty(programs)) return;
                dynamic instance = Activator.CreateInstance(shell);
                dynamic shortcut = instance.CreateShortcut(Path.Combine(programs, "Sleeping Dogs Mod Manager.lnk"));
                shortcut.TargetPath = app;
                shortcut.WorkingDirectory = Files.Root(game);
                shortcut.Description = "Manage mods for Sleeping Dogs: Definitive Edition";
                shortcut.Save();
            }
            catch (Exception e) { Console.Error.WriteLine("Shortcut: " + e.Message); }
        }
    }

    internal sealed class ManagerWindow : Form
    {
        static readonly Color Canvas = Color.FromArgb(17, 25, 34);
        static readonly Color PanelColor = Color.FromArgb(27, 38, 48);
        static readonly Color Ink = Color.FromArgb(237, 244, 246);
        static readonly Color Muted = Color.FromArgb(175, 193, 205);
        static readonly Color Accent = Color.FromArgb(131, 224, 201);
        readonly bool setup;
        readonly ComboBox game = new ComboBox();
        readonly Label status = new Label();
        readonly ListView mods = new ListView();
        readonly TextBox search = new TextBox();
        readonly PictureBox art = new PictureBox();
        readonly Label title = new Label();
        readonly Label description = new Label();
        readonly FlowLayoutPanel detailActions = new FlowLayoutPanel();
        readonly ImageList icons = new ImageList { ImageSize = new Size(96, 54), ColorDepth = ColorDepth.Depth32Bit };
        Button toggle, remove, openFolder;
        string folder;
        List<Files.ModInfo> loaded = new List<Files.ModInfo>();
        bool busy;

        internal ManagerWindow(bool setup)
        {
            this.setup = setup;
            Text = setup ? "Sleeping Dogs Mod Toolkit Setup" : "Sleeping Dogs Mod Manager";
            MinimumSize = new Size(820, setup ? 350 : 540);
            ClientSize = new Size(1120, setup ? 360 : 710);
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = Canvas; ForeColor = Ink; Font = new Font("Segoe UI", 10F);
            AutoScaleMode = AutoScaleMode.Dpi;

            var body = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(30, 22, 30, 19), ColumnCount = 1 };
            body.RowCount = 6;
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 59));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 42));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 48));
            body.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 45));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 30));
            Controls.Add(body);

            body.Controls.Add(new Label {
                Text = setup ? "Install the mod toolkit" : "Sleeping Dogs Mod Manager", Dock = DockStyle.Fill,
                Font = new Font("Segoe UI Semibold", 25F), ForeColor = Ink
            }, 0, 0);
            var locations = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 3, Margin = Padding.Empty };
            locations.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 103));
            locations.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            locations.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 108));
            locations.Controls.Add(new Label { Text = "Game folder", AutoSize = true, Margin = new Padding(0,7,0,0), ForeColor = Muted });
            game.Dock = DockStyle.Fill; game.BackColor = PanelColor; game.ForeColor = Ink;
            game.SelectionChangeCommitted += delegate { SelectGame(); };
            game.KeyDown += delegate(object sender, KeyEventArgs e) { if (e.KeyCode == Keys.Enter) SelectGame(); };
            locations.Controls.Add(game);
            locations.Controls.Add(Action("Browse…", Browse));
            body.Controls.Add(locations, 0, 1);

            var top = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false, Margin = Padding.Empty };
            if (setup)
            {
                top.Controls.Add(Action("Install toolkit", Install));
                top.Controls.Add(Action("Open manager", LaunchManager));
                top.Controls.Add(Action("Remove loader", Uninstall));
                body.Controls.Add(new Label {
                    AutoSize = true, ForeColor = Muted, Padding = new Padding(0, 17, 0, 0),
                    Text = "Setup adds the loader, Mod Manager, and authoring tools to the selected game folder.\n\n" +
                           "Import your mod ZIPs or folders from the desktop manager after installation."
                }, 0, 3);
            }
            else
            {
                top.Controls.Add(Action("Import ZIP", () => Import(true)));
                top.Controls.Add(Action("Import folder", () => Import(false)));
                top.Controls.Add(Action("Create mod", CreateMod));
                top.Controls.Add(Action("Build mod ZIP", Package));
                top.Controls.Add(new Label {Text = "Filter", AutoSize = true, Margin = new Padding(16, 8, 2, 0), ForeColor = Muted});
                search.Width = 155; search.BackColor = PanelColor; search.ForeColor = Ink; search.Margin = new Padding(4,6,0,0);
                search.TextChanged += delegate { RefreshList(); };
                top.Controls.Add(search);
                body.Controls.Add(Library(), 0, 3);
            }
            body.Controls.Add(top, 0, 2);

            var bottom = new FlowLayoutPanel { Dock = DockStyle.Fill, Margin = Padding.Empty };
            if (!setup) { bottom.Controls.Add(Action("Launch game", LaunchGame)); bottom.Controls.Add(Action("Open mods folder", OpenMods)); }
            bottom.Controls.Add(Action("Read documentation", OpenDocs));
            body.Controls.Add(bottom, 0, 4);
            status.Dock = DockStyle.Fill; status.ForeColor = Accent; status.AutoEllipsis = true;
            status.Padding = new Padding(1,5,0,0);
            body.Controls.Add(status, 0, 5);
            Shown += delegate {
                try
                {
                    foreach (var path in Files.Detect()) game.Items.Add(path);
                    if (game.Items.Count != 0) { game.SelectedIndex = 0; SelectGame(); }
                    else SetStatus("Choose the folder containing sdhdship.exe.");
                }
                catch (Exception e) { SetStatus("Choose a game folder. " + e.Message); }
            };
        }

        Control Library()
        {
            var split = new SplitContainer {
                Dock = DockStyle.Fill, BackColor = Canvas, Margin = Padding.Empty, FixedPanel = FixedPanel.Panel2,
                Size = new Size(1058, 400), Panel1MinSize = 245, Panel2MinSize = 300, SplitterDistance = 590
            };
            mods.Dock = DockStyle.Fill; mods.FullRowSelect = true; mods.HideSelection = false; mods.MultiSelect = false;
            mods.BackColor = PanelColor; mods.ForeColor = Ink; mods.BorderStyle = BorderStyle.None;
            mods.View = View.Details; mods.SmallImageList = icons; mods.HeaderStyle = ColumnHeaderStyle.Nonclickable;
            mods.Columns.Add("Mod", 370); mods.Columns.Add("Status", 104);
            mods.SelectedIndexChanged += delegate { ShowSelection(); };
            mods.Resize += delegate { mods.Columns[0].Width = Math.Max(135, mods.ClientSize.Width - 116); };
            split.Panel1.Controls.Add(mods);

            var card = new TableLayoutPanel {
                Dock = DockStyle.Fill, BackColor = PanelColor, Padding = new Padding(16), ColumnCount = 1, RowCount = 4,
            };
            card.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            card.RowStyles.Add(new RowStyle(SizeType.Absolute, 41));
            card.RowStyles.Add(new RowStyle(SizeType.Absolute, 75));
            card.RowStyles.Add(new RowStyle(SizeType.Absolute, 43));
            art.Dock = DockStyle.Fill; art.SizeMode = PictureBoxSizeMode.Zoom; art.BackColor = Canvas;
            card.Controls.Add(art, 0, 0);
            title.Dock = DockStyle.Fill; title.Font = new Font("Segoe UI Semibold", 16F); title.AutoEllipsis = true;
            card.Controls.Add(title, 0, 1);
            description.Dock = DockStyle.Fill; description.ForeColor = Muted; description.AutoEllipsis = true;
            card.Controls.Add(description, 0, 2);
            detailActions.Dock = DockStyle.Fill; detailActions.WrapContents = false; detailActions.Margin = Padding.Empty;
            toggle = Action("Disable", Toggle); remove = Action("Remove", Remove); openFolder = Action("Open folder", OpenSelected);
            detailActions.Controls.AddRange(new Control[]{ toggle, remove, openFolder });
            card.Controls.Add(detailActions, 0, 3);
            split.Panel2.Controls.Add(card);
            return split;
        }

        Button Action(string label, Action callback)
        {
            var button = new Button { Text = label, AutoSize = true, Height = 34, FlatStyle = FlatStyle.Flat,
                BackColor = PanelColor, ForeColor = Ink, Padding = new Padding(7,0,7,0), Margin = new Padding(0,2,7,0) };
            button.FlatAppearance.BorderColor = Color.FromArgb(69, 92, 102);
            button.FlatAppearance.MouseOverBackColor = Color.FromArgb(40, 67, 74);
            button.Click += delegate { Run(callback); };
            return button;
        }

        void SetStatus(string text) { status.Text = text; }
        void Run(Action operation)
        {
            if (busy) return;
            try { operation(); }
            catch (Exception e) { MessageBox.Show(this, e.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning); }
        }
        async void RunInBackground(string text, Action operation, Action done)
        {
            if (busy) return;
            busy = true;
            UseWaitCursor = true;
            SetStatus(text);
            try { await Task.Run(operation); done(); }
            catch (Exception e) { SetStatus("Operation failed."); MessageBox.Show(this, e.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning); }
            finally { UseWaitCursor = false; busy = false; }
        }

        void SelectGame()
        {
            if (busy) return;
            try
            {
                folder = Files.GameFrom(game.Text);
                var build = Files.Build(folder);
                SetStatus(build + (File.Exists(Path.Combine(folder, "dinput8.dll")) ? " · Loader present" : ""));
                if (!setup) Reload();
            }
            catch (Exception e) { folder = null; SetStatus(e.Message); if (!setup) Reload(); }
        }

        void Browse()
        {
            using (var dialog = new FolderBrowserDialog { Description = "Select the folder containing sdhdship.exe.", ShowNewFolderButton = false })
            {
                if (folder != null) dialog.SelectedPath = folder;
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                game.Text = dialog.SelectedPath;
                SelectGame();
            }
        }

        string Game()
        {
            folder = Files.GameFrom(game.Text);
            return folder;
        }

        void Install()
        {
            string target = Game();
            RunInBackground("Installing the loader, manager, and authoring tools…", () => {
                try
                {
                    using (var payload = Files.EmbeddedPayload()) Files.Install(target, payload);
                }
                catch (UnauthorizedAccessException)
                {
                    var elevated = new ProcessStartInfo(Application.ExecutablePath, "--install \"" + target + "\"") {
                        UseShellExecute = true, Verb = "runas"
                    };
                    using (var process = Process.Start(elevated))
                    {
                        process.WaitForExit();
                        if (process.ExitCode != 0) throw new IOException("Windows did not complete the elevated installation.");
                    }
                }
                Program.TryShortcut(target);
            }, () => SetStatus("Installed · " + Files.Build(target)));
        }

        void Uninstall()
        {
            string target = Game();
            if (MessageBox.Show(this, "Remove the loader from this game folder? Installed mods, settings, and tools will be kept.",
                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            Files.Uninstall(target); SetStatus("Loader removed. Mods and settings kept.");
        }

        void LaunchManager()
        {
            string app = Path.Combine(Files.Root(Game()), Files.ManagerExe);
            if (!File.Exists(app)) throw new InvalidOperationException("Install the toolkit first.");
            Process.Start(new ProcessStartInfo(app) { WorkingDirectory = Path.GetDirectoryName(app), UseShellExecute = true });
        }

        void LaunchGame()
        {
            string target = Game();
            if (Files.Build(target) == "Steam v1.0") Process.Start(new ProcessStartInfo("steam://run/307690") { UseShellExecute = true });
            else Process.Start(new ProcessStartInfo(Path.Combine(target, Files.GameExe)) { WorkingDirectory = target, UseShellExecute = true });
        }

        void OpenDocs()
        {
            string baseFolder = folder != null ? Files.Root(folder) : AppDomain.CurrentDomain.BaseDirectory;
            string guide = Path.Combine(baseFolder, "docs", "GETTING-STARTED.html");
            if (!File.Exists(guide)) guide = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "GETTING-STARTED.html");
            if (!File.Exists(guide)) guide = Files.BundledGuide();
            if (guide == null) throw new FileNotFoundException("Install the toolkit first to open the bundled guide.");
            Process.Start(new ProcessStartInfo(guide) { UseShellExecute = true });
        }

        void OpenMods() { Open(Path.Combine(Files.Root(Game()), "mods")); }
        static void Open(string path)
        {
            if (!Directory.Exists(path)) throw new DirectoryNotFoundException(path);
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }

        void Import(bool zip)
        {
            string target = Game();
            string selected;
            if (zip)
            {
                using (var dialog = new OpenFileDialog{ Filter = "Mod ZIP (*.zip)|*.zip", CheckFileExists = true })
                {
                    if (dialog.ShowDialog(this) != DialogResult.OK) return;
                    selected = dialog.FileName;
                }
            }
            else
            {
                using (var dialog = new FolderBrowserDialog{ Description = "Select a mod folder that contains mod.ini.", ShowNewFolderButton = false })
                {
                    if (dialog.ShowDialog(this) != DialogResult.OK) return;
                    selected = dialog.SelectedPath;
                }
            }
            string id = null;
            RunInBackground("Importing mod…", () => id = Files.CopyMod(target, selected, zip), () => {
                Reload(id);
                var item = loaded.Single(m => string.Equals(m.Id, id, StringComparison.OrdinalIgnoreCase));
                SetStatus(item.Enabled ? "Imported " + id + ". Launch the game to load it." :
                    "Imported " + id + " as disabled. Enable its required mods first.");
            });
        }

        void CreateMod()
        {
            string id = Ask("Create mod", "Mod ID (lowercase, underscores allowed)", "");
            if (id == null) return;
            Files.CheckId(id);
            using (var dialog = new FolderBrowserDialog{ Description = "Choose where to create the mod project.",
                SelectedPath = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments) })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                string path = Path.Combine(dialog.SelectedPath, id);
                Files.Starter(path,id);
                SetStatus("Created project " + path);
                Open(path);
            }
        }

        static string Ask(string caption, string prompt, string value)
        {
            using (var dialog = new Form { Text = caption, StartPosition = FormStartPosition.CenterParent,
                FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false, MinimizeBox = false,
                ClientSize = new Size(400, 126), BackColor = Canvas, ForeColor = Ink })
            {
                var label = new Label { Text = prompt, Left = 14, Top = 14, AutoSize = true };
                var input = new TextBox { Text = value, Left = 14, Top = 40, Width = 370 };
                var ok = new Button { Text = "Create", Left = 309, Top = 78, DialogResult = DialogResult.OK };
                var cancel = new Button { Text = "Cancel", Left = 226, Top = 78, DialogResult = DialogResult.Cancel };
                dialog.Controls.AddRange(new Control[]{label,input,ok,cancel});
                dialog.AcceptButton = ok; dialog.CancelButton = cancel;
                return dialog.ShowDialog() == DialogResult.OK ? input.Text.Trim() : null;
            }
        }

        void Package()
        {
            string target = Game();
            string source;
            using (var dialog = new FolderBrowserDialog{ Description = "Select the project folder containing mod.ini and src.", ShowNewFolderButton = false })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                source = dialog.SelectedPath;
            }
            using (var dialog = new SaveFileDialog { Filter = "Mod ZIP (*.zip)|*.zip", FileName = Path.GetFileName(source) + ".zip" })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                string output = dialog.FileName;
                RunInBackground("Building mod ZIP…", () => Files.Package(target, source, output), () => SetStatus("Created " + output));
            }
        }

        void Reload(string id = null)
        {
            loaded = folder == null ? new List<Files.ModInfo>() :
                Files.Mods(folder).OrderBy(m => m.Name, StringComparer.CurrentCultureIgnoreCase).ToList();
            RefreshList(id);
        }

        void RefreshList(string id = null)
        {
            var selected = Selected();
            if (id == null && selected != null) id = selected.Id;
            mods.BeginUpdate();
            try
            {
                mods.Items.Clear();
                icons.Images.Clear();
                foreach (var mod in loaded)
                {
                    if ((mod.Name + " " + mod.Id + " " + mod.Description).IndexOf(search.Text, StringComparison.OrdinalIgnoreCase) < 0) continue;
                    int icon = -1;
                    using (var image = LoadArt(mod))
                    {
                        if (image != null)
                        {
                            // ImageList realizes these images lazily, so keep its own Bitmap alive.
                            var small = new Bitmap(96, 54);
                            using (var g = Graphics.FromImage(small))
                            {
                                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                                g.DrawImage(image, 0, 0, 96, 54);
                            }
                            icon = icons.Images.Count;
                            icons.Images.Add(small);
                        }
                    }
                    var row = new ListViewItem(mod.Name, icon) { Tag = mod };
                    row.SubItems.Add(mod.Enabled ? "Enabled" : "Disabled");
                    mods.Items.Add(row);
                    if (string.Equals(id, mod.Id, StringComparison.OrdinalIgnoreCase)) row.Selected = true;
                }
                if (mods.SelectedItems.Count == 0 && mods.Items.Count > 0) mods.Items[0].Selected = true;
            }
            finally { mods.EndUpdate(); }
            ShowSelection();
        }

        Files.ModInfo Selected()
        {
            return mods.SelectedItems.Count > 0 ? mods.SelectedItems[0].Tag as Files.ModInfo : null;
        }
        Bitmap LoadArt(Files.ModInfo mod)
        {
            string path = mod.Thumbnail(folder);
            if (path == null) return null;
            try { using (var file = Image.FromFile(path)) return new Bitmap(file); }
            catch (ArgumentException) { return null; }
            catch (IOException) { return null; }
            catch (OutOfMemoryException) { return null; }
        }
        void ShowSelection()
        {
            if (setup) return;
            var mod = Selected();
            var old = art.Image;
            art.Image = mod == null ? null : LoadArt(mod);
            if (old != null) old.Dispose();
            title.Text = mod == null ? (loaded.Count == 0 ? "No mods installed" : "No matching mods") : mod.Name;
            description.Text = mod == null ? "Import a mod ZIP or create a project." :
                mod.Description + (mod.Requires.Length > 0 ? "\nRequires " + string.Join(", ", mod.Requires) : "");
            detailActions.Visible = mod != null;
            if (mod != null) toggle.Text = mod.Enabled ? "Disable" : "Enable";
        }
        void Toggle()
        {
            var item = Selected(); if (item == null) return;
            Files.MoveMod(Game(), item, false);
            Reload(item.Id);
            SetStatus("Updated " + item.Name + ". Launch the game to apply the change.");
        }
        void Remove()
        {
            var item = Selected(); if (item == null) return;
            if (MessageBox.Show(this, "Move " + item.Name + " to mods-removed? You can import the folder again later.",
                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            Files.MoveMod(Game(), item, true);
            Reload();
            SetStatus("Moved " + item.Name + " to mods-removed.");
        }
        void OpenSelected() { var item = Selected(); if (item != null) Open(item.Folder); }
    }
}
