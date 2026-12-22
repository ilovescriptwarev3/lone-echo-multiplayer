// Lone Echo Multiplayer: installer and updater (one exe, .NET Framework 4.x, part of Windows).
//
// Carries the mod files it was built with. When it opens it asks GitHub for the latest release and
// uses that one instead if it is newer. Downloads are checked against GitHub's SHA-256.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Linq;
using System.Net;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("Lone Echo Multiplayer Setup")]
[assembly: AssemblyProduct("Lone Echo Multiplayer")]

class Release {
    public Version Ver;
    public string Notes = "";
    public Dictionary<string, string> Url = new Dictionary<string, string>(), Sha = new Dictionary<string, string>();
}

static class Mod {
    public const string Repo = "ilovescriptwarev3/lone-echo-multiplayer", Product = "Lone Echo Multiplayer", Ini = "loneecho_mp.ini";
    public static readonly string[] Dlls = { "dinput8.dll", "loneecho_photon.dll" };
#if TEST
    static readonly string Api = Environment.GetEnvironmentVariable("LEMP_API") ?? "https://api.github.com";
#else
    const string Api = "https://api.github.com";
#endif
    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    static extern int GetPrivateProfileString(string s, string k, string d, StringBuilder o, int n, string f);
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool WritePrivateProfileString(string s, string k, string v, string f);

    // ---- what this exe carries
    static byte[] Res(string name) {
        using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name)) {
            byte[] b = new byte[s.Length];
            int at = 0, n;
            while (at < b.Length && (n = s.Read(b, at, b.Length - at)) > 0) at += n;
            return b;
        }
    }
    public static Version Carried { get { return ParseVer(Encoding.ASCII.GetString(Res("version.txt"))); } }
    public static Version ParseVer(string s) {
        Match m = Regex.Match(s ?? "", @"(\d+)\.(\d+)(?:\.(\d+))?");
        return m.Success ? new Version(int.Parse(m.Groups[1].Value), int.Parse(m.Groups[2].Value), m.Groups[3].Success ? int.Parse(m.Groups[3].Value) : 0) : null;
    }

    // ---- the game
    public static bool IsGame(string dir) { return !string.IsNullOrEmpty(dir) && File.Exists(Path.Combine(dir, "loneecho.exe")); }
    // The mod only works with one build of loneecho.exe, known by the build time in its header
    // (the same check as LE_TIMESTAMP in fakehmd.c). The game has no version in its file properties.
    const uint GameStamp = 0x5E87A5F2;
    public const string GameName = "Lone Echo 3.17.4";
    public static bool RightGame(string dir) {
        try {
            using (BinaryReader b = new BinaryReader(new FileStream(Path.Combine(dir, "loneecho.exe"), FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))) {
                if (b.ReadUInt16() != 0x5A4D) return false;
                b.BaseStream.Position = 0x3C;
                b.BaseStream.Position = b.ReadUInt32();
                if (b.ReadUInt32() != 0x4550) return false;
                b.ReadUInt32();
                return b.ReadUInt32() == GameStamp;
            }
        } catch (EndOfStreamException) { return false; }
    }
    public const string WrongGame = "This is a different version of the game, and the mod needs " + GameName + ". Update Lone Echo in the Meta Horizon app, then press CHECK AGAIN.";
    public static string Find() {
        List<string> roots = new List<string>();
        try {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(@"Software\Oculus VR, LLC\Oculus\Libraries"))
                if (k != null) foreach (string n in k.GetSubKeyNames()) using (RegistryKey l = k.OpenSubKey(n)) roots.Add(l.GetValue("OriginalPath") as string);
        } catch (Exception) { }
        foreach (DriveInfo d in DriveInfo.GetDrives()) {
            if (d.DriveType != DriveType.Fixed) continue;
            foreach (string p in new[] { @"Program Files\Meta Horizon\Software", @"Program Files\Oculus\Software", @"Meta Horizon\Software", @"Oculus\Software", "Oculus", "OculusLibrary", @"Games\Oculus" })
                roots.Add(d.Name + p);
        }
        foreach (string r in roots) {
            if (string.IsNullOrEmpty(r)) continue;
            foreach (string mid in new[] { @"\Software", "" }) {
                string t = r.TrimEnd('\\') + mid + @"\ready-at-dawn-lone-echo\bin\win7";
                if (IsGame(t)) return t;
            }
        }
        return "";
    }
    public static bool Ours(string file) {
        return File.Exists(file) && FileVersionInfo.GetVersionInfo(file).ProductName == Product;
    }
    // null = not installed, 0.0 = a build from before versions existed
    public static Version Installed(string dir) {
        string f = Path.Combine(dir, Dlls[0]);
        if (!IsGame(dir) || !File.Exists(f)) return null;
        if (Ours(f)) return ParseVer(FileVersionInfo.GetVersionInfo(f).ProductVersion);
        return File.Exists(Path.Combine(dir, Ini)) ? new Version(0, 0) : null;
    }

    // ---- App IDs (online rooms, voice)
    public static string GetId(string ini, string key) {
        StringBuilder b = new StringBuilder(128);
        if (!File.Exists(ini)) return "";
        GetPrivateProfileString("photon", key, "", b, b.Capacity, ini);
        return b.ToString().Trim();
    }
    public static bool IsId(string s) { Guid g; return Guid.TryParseExact((s ?? "").Trim(), "D", out g); }
    static void Set(string ini, string key, string val) {
        if (!WritePrivateProfileString("photon", key, val, ini)) throw new UnauthorizedAccessException("Could not write " + ini);
    }

    // ---- GitHub
    public static Release Latest() {   // null = no release yet
        ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
        HttpWebRequest q = (HttpWebRequest)WebRequest.Create(Api + "/repos/" + Repo + "/releases/latest");
        q.UserAgent = "LoneEchoMP-Setup";
        q.Accept = "application/vnd.github+json";
        q.Timeout = 10000;
        string json;
        try {
            using (WebResponse r = q.GetResponse()) using (StreamReader s = new StreamReader(r.GetResponseStream(), Encoding.UTF8)) json = s.ReadToEnd();
        } catch (WebException e) {
            HttpWebResponse h = e.Response as HttpWebResponse;
            if (h != null && h.StatusCode == HttpStatusCode.NotFound) return null;
            throw;
        }
        Dictionary<string, object> o = (Dictionary<string, object>)new JavaScriptSerializer().DeserializeObject(json);
        Release rel = new Release { Ver = ParseVer(o["tag_name"] as string), Notes = (o["body"] as string) ?? "" };
        foreach (Dictionary<string, object> a in (object[])o["assets"]) {
            string n = (string)a["name"], dig = a.ContainsKey("digest") ? a["digest"] as string : null;
            rel.Url[n] = (string)a["browser_download_url"];
            if (dig != null && dig.StartsWith("sha256:")) rel.Sha[n] = dig.Substring(7);
        }
        return rel.Ver != null && Dlls.All(d => rel.Url.ContainsKey(d) && rel.Sha.ContainsKey(d)) ? rel : null;
    }
    static byte[] Download(Release r, string name) {
        using (WebClient w = new WebClient()) {
            w.Headers["User-Agent"] = "LoneEchoMP-Setup";
            byte[] b = w.DownloadData(r.Url[name]);
            using (SHA256 h = SHA256.Create())
                if (!string.Equals(BitConverter.ToString(h.ComputeHash(b)).Replace("-", ""), r.Sha[name], StringComparison.OrdinalIgnoreCase))
                    throw new Exception("The download of " + name + " was damaged. Nothing was changed. Please try again.");
            return b;
        }
    }

    // ---- doing it. from = null: the files in this exe
    public static void Install(string dir, Release from, string idRt, string idVo) {
        CheckReady(dir);
        if (!RightGame(dir)) throw new Exception(WrongGame);
        Dictionary<string, byte[]> files = new Dictionary<string, byte[]>();
        foreach (string d in Dlls) files[d] = from == null ? Res(d) : Download(from, d);   // everything first, then write
        List<string> done = new List<string>();
        try {
            foreach (string d in Dlls) {
                string f = Path.Combine(dir, d);
                File.WriteAllBytes(f + ".new", files[d]);
            }
            foreach (string d in Dlls) {
                string f = Path.Combine(dir, d), old = f + ".old";
                if (File.Exists(old)) File.Delete(old);
                // another mod's dinput8.dll is kept and comes back on uninstall
                if (File.Exists(f) && !Ours(f) && Installed(dir) == null && !File.Exists(f + ".backup")) File.Copy(f, f + ".backup");
                if (File.Exists(f)) File.Move(f, old);
                done.Add(d);
                File.Move(f + ".new", f);
            }
            string ini = Path.Combine(dir, Ini);
            if (!File.Exists(ini)) File.WriteAllBytes(ini, Res(Ini));
            if (IsId(idRt)) Set(ini, "realtime", idRt.Trim());
            if (IsId(idVo)) Set(ini, "voice", idVo.Trim());
        } catch (Exception) {   // put the previous version back
            foreach (string d in done) {
                string f = Path.Combine(dir, d);
                try { if (File.Exists(f + ".old")) { if (File.Exists(f)) File.Delete(f); File.Move(f + ".old", f); } } catch (Exception) { }
            }
            foreach (string d in Dlls) try { File.Delete(Path.Combine(dir, d + ".new")); } catch (Exception) { }
            throw;
        }
        foreach (string d in Dlls) try { File.Delete(Path.Combine(dir, d + ".old")); } catch (Exception) { }
    }
    public static void Uninstall(string dir) {
        CheckReady(dir);
        foreach (string d in Dlls) File.Delete(Path.Combine(dir, d));
        string b = Path.Combine(dir, Dlls[0] + ".backup");
        if (File.Exists(b)) File.Move(b, Path.Combine(dir, Dlls[0]));
        File.Delete(Path.Combine(dir, Ini));
        foreach (string f in Directory.GetFiles(dir, "loneecho_mp*.log")) File.Delete(f);
    }
    static void CheckReady(string dir) {
        if (!IsGame(dir)) throw new Exception("Lone Echo isn't in that folder. Pick the folder that has loneecho.exe in it.");
        foreach (Process p in Process.GetProcessesByName("loneecho")) throw new Exception("Lone Echo is running. Close the game first, then try again.");
    }
}

// ------------------------------------------------------------------ looks
static class Look {
    public static readonly Color Back = Color.FromArgb(24, 29, 36), Box = Color.FromArgb(10, 13, 17), Text = Color.FromArgb(240, 244, 246),
        Dim = Color.FromArgb(150, 165, 175), Teal = Color.FromArgb(90, 220, 215), Amber = Color.FromArgb(255, 180, 80), Btn = Color.FromArgb(48, 60, 76),
        Go = Color.FromArgb(20, 110, 115), Stop = Color.FromArgb(105, 48, 34);
}
class MpButton : Button {
    bool hot;
    public Color Fill = Look.Btn;
    public MpButton(string text, int x, int y, int w, int h, Color fill) {
        Text = text; SetBounds(x, y, w, h); Fill = fill;
        Font = new Font("Segoe UI Semibold", 11f); ForeColor = Look.Text;
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true);
        Cursor = Cursors.Hand;
    }
    protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { hot = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnPaint(PaintEventArgs e) {
        Graphics g = e.Graphics;
        g.Clear(Parent == null ? Look.Back : Parent.BackColor);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        int c = Height / 5, w = Width - 1, h = Height - 1;
        Point[] p = { new Point(c, 0), new Point(w, 0), new Point(w, h - c), new Point(w - c, h), new Point(0, h), new Point(0, c) };
        Color fill = !Enabled ? Color.FromArgb(34, 40, 49) : hot ? ControlPaint.Light(Fill, 0.35f) : Fill;
        using (SolidBrush b = new SolidBrush(fill)) g.FillPolygon(b, p);
        using (Pen pen = new Pen(!Enabled ? Color.FromArgb(60, 70, 80) : Focused || hot ? Look.Text : Color.FromArgb(110, 126, 138))) g.DrawPolygon(pen, p);
        TextRenderer.DrawText(g, Text, Font, ClientRectangle, Enabled ? Look.Text : Color.FromArgb(110, 122, 132), TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine);
    }
}

class IdDialog : Form {
    public readonly TextBox Rt, Vo;
    static TextBox Box(Control parent, string label, string val, int y) {
        parent.Controls.Add(new Label { Text = label, ForeColor = Look.Dim, Bounds = new Rectangle(24, y, 420, 22) });
        TextBox t = new TextBox { Text = val, Bounds = new Rectangle(24, y + 24, 420, 28), BackColor = Look.Box, ForeColor = Look.Text, BorderStyle = BorderStyle.FixedSingle, Font = new Font("Consolas", 11f) };
        parent.Controls.Add(t);
        return t;
    }
    public IdDialog(string rt, string vo) {
        AutoScaleDimensions = new SizeF(96, 96); AutoScaleMode = AutoScaleMode.Dpi;
        Text = "Photon App IDs"; BackColor = Look.Back; ForeColor = Look.Text; Font = new Font("Segoe UI", 9.75f);
        FormBorderStyle = FormBorderStyle.FixedDialog; MaximizeBox = MinimizeBox = false; StartPosition = FormStartPosition.CenterParent; ClientSize = new Size(468, 262);
        Controls.Add(new Label { Text = "Room codes and voice chat need these two IDs. You and your friend must use the same ones.", ForeColor = Look.Text, Bounds = new Rectangle(24, 14, 420, 42) });
        Rt = Box(this, "Realtime App ID", rt, 62); Vo = Box(this, "Voice App ID (for voice chat)", vo, 128);
        MpButton ok = new MpButton("SAVE", 324, 204, 120, 38, Look.Go), no = new MpButton("CANCEL", 192, 204, 120, 38, Look.Btn);
        ok.Click += delegate {
            if (!Mod.IsId(Rt.Text) || (Vo.Text.Trim() != "" && !Mod.IsId(Vo.Text)))
                MessageBox.Show(this, "That doesn't look like an App ID. It should look like\n12345678-1234-1234-1234-123456789abc", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            else DialogResult = DialogResult.OK;
        };
        no.Click += delegate { DialogResult = DialogResult.Cancel; };
        Controls.Add(ok); Controls.Add(no); AcceptButton = ok; CancelButton = no;
    }
}

// ------------------------------------------------------------------ the window
class SetupForm : Form {
    readonly TextBox path;
    readonly Label inst, upd, online, msg;
    readonly MpButton go, remove, ids, browse, again;
    Release latest;
    bool busy, checking;
    string idRt = "", idVo = "";

    Label Row(string name, int y) {
        Controls.Add(new Label { Text = name, ForeColor = Look.Dim, Bounds = new Rectangle(30, y, 130, 26), TextAlign = ContentAlignment.MiddleLeft });
        Label v = new Label { Bounds = new Rectangle(160, y, 300, 26), TextAlign = ContentAlignment.MiddleLeft, Font = new Font("Segoe UI Semibold", 10.5f), AutoEllipsis = true };
        Controls.Add(v);
        return v;
    }
    MpButton Add(MpButton b, EventHandler click) { b.Click += click; Controls.Add(b); return b; }

    public SetupForm(string dir) {
        AutoScaleDimensions = new SizeF(96, 96); AutoScaleMode = AutoScaleMode.Dpi;
        Text = "Lone Echo Multiplayer"; BackColor = Look.Back; ForeColor = Look.Text; Font = new Font("Segoe UI", 10f);
        FormBorderStyle = FormBorderStyle.FixedSingle; MaximizeBox = false; StartPosition = FormStartPosition.CenterScreen; ClientSize = new Size(620, 448);
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch (Exception) { }
        Controls.Add(new Label { Text = "LONE ECHO MULTIPLAYER", Font = new Font("Consolas", 21f, FontStyle.Bold), Bounds = new Rectangle(26, 18, 560, 42) });
        Controls.Add(new Panel { BackColor = Look.Teal, Bounds = new Rectangle(30, 64, 560, 2) });

        Controls.Add(new Label { Text = "Lone Echo folder", ForeColor = Look.Dim, Bounds = new Rectangle(30, 80, 300, 24) });
        path = new TextBox { Bounds = new Rectangle(30, 106, 440, 28), BackColor = Look.Box, ForeColor = Look.Text, BorderStyle = BorderStyle.FixedSingle, ReadOnly = true, TabStop = false };
        Controls.Add(path);
        browse = Add(new MpButton("BROWSE", 482, 102, 108, 34, Look.Btn), delegate { Browse(); });
        inst = Row("Installed", 156);
        upd = Row("Newest", 190);
        again = Add(new MpButton("CHECK AGAIN", 462, 186, 128, 34, Look.Btn), async delegate { await Check(); });
        online = Row("Rooms and voice", 224);
        ids = Add(new MpButton("APP IDS", 462, 224, 128, 34, Look.Btn), delegate { EditIds(); });
        go = Add(new MpButton("INSTALL", 30, 280, 400, 58, Look.Go) { Font = new Font("Segoe UI Semibold", 15f) }, async delegate { await Run(false); });
        remove = Add(new MpButton("UNINSTALL", 446, 280, 144, 58, Look.Stop), async delegate { await Run(true); });
        msg = new Label { Bounds = new Rectangle(30, 352, 560, 84), ForeColor = Look.Dim };
        Controls.Add(msg);

        path.Text = Mod.IsGame(dir) ? dir : Mod.Find();
        LoadIds();
        Say(path.Text == "" ? "Couldn't find Lone Echo by itself. Press BROWSE and pick loneecho.exe (in the game's bin\\win7 folder)." : "", Look.Amber);
        ShowState();
        ActiveControl = go;
    }
    void LoadIds() {   // the game's own settings first, then a loneecho_mp.ini next to this exe
        foreach (string f in new[] { Path.Combine(path.Text == "" ? "." : path.Text, Mod.Ini), Path.Combine(Path.GetDirectoryName(Application.ExecutablePath), Mod.Ini) }) {
            if (!Mod.IsId(idRt) && Mod.IsId(Mod.GetId(f, "realtime"))) idRt = Mod.GetId(f, "realtime");
            if (!Mod.IsId(idVo) && Mod.IsId(Mod.GetId(f, "voice"))) idVo = Mod.GetId(f, "voice");
        }
    }
    void Say(string t, Color c) { msg.ForeColor = c; msg.Text = t; }
    static void Put(Label l, string t, Color c) { l.Text = t; l.ForeColor = c; }

    Version Target { get { return latest != null && latest.Ver > Mod.Carried ? latest.Ver : Mod.Carried; } }
    void ShowState() {
        bool game = Mod.IsGame(path.Text), right = game && Mod.RightGame(path.Text);
        Version v = game ? Mod.Installed(path.Text) : null, t = Target;
        Put(inst, !game ? "-" : v == null ? "Not installed" : v.Major + v.Minor == 0 && v.Build < 0 ? "An older version" : "Version " + v, v == null ? Look.Dim : Look.Text);
        bool rt = Mod.IsId(idRt), vo = Mod.IsId(idVo);
        Put(online, rt && vo ? "Ready" : rt ? "Rooms only, no voice" : "Not set up (IP address only)", rt && vo ? Look.Teal : Look.Amber);
        if (game && !right && !busy) Say(Mod.WrongGame, Look.Amber);
        go.Text = game && !right ? "WRONG GAME VERSION" : v == null ? "INSTALL" : v < t ? "UPDATE TO " + t : v > t ? "INSTALLED" : "REINSTALL";
        go.Fill = v != null && v >= t ? Look.Btn : Look.Go;
        go.Enabled = right && !busy && !checking && !(v != null && v > t);   // never offer an older version
        remove.Enabled = v != null && !busy;
        browse.Enabled = ids.Enabled = !busy;
        again.Enabled = !busy && !checking;
        go.Invalidate();
    }

    public async Task Check() {
        checking = true;
        Put(upd, "Checking GitHub...", Look.Dim);
        ShowState();
        try {
            latest = await Task.Run(() => Mod.Latest());
            if (latest == null) Put(upd, "Version " + Mod.Carried + " (nothing newer online)", Look.Text);
            else Put(upd, "Version " + Target + (latest.Ver > Mod.Carried ? " (from GitHub)" : ""), Look.Text);
        } catch (Exception) {
            latest = null;
            Put(upd, "Version " + Mod.Carried + " (couldn't reach GitHub)", Look.Amber);
        }
        checking = false;
        if (Mod.IsGame(path.Text) && Mod.RightGame(path.Text)) {
            Version v = Mod.Installed(path.Text);
            if (v != null && v < Target) Say("There's an update! " + (latest != null && latest.Ver == Target ? FirstLines(latest.Notes) : ""), Look.Teal);
            else if (v != null && v >= Target) Say(latest == null && v > Target ? "Your version is newer than the one in this installer." : "You're up to date.", Look.Teal);
        }
        ShowState();
        if (go.Enabled) ActiveControl = go;
    }
    static string FirstLines(string s) {
        s = string.Join("\n", s.Replace("\r", "").Split('\n').Where(l => l.Trim() != "").Take(3));
        return s.Length > 220 ? s.Substring(0, 220) + "..." : s;
    }

    async Task Run(bool uninstall) {
        if (busy) return;
        string dir = path.Text;
        if (uninstall && !Program.Auto && MessageBox.Show(this, "Remove the multiplayer mod and its settings from Lone Echo?\nYour game and saves stay as they are.", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
        busy = true;
        Release from = latest != null && latest.Ver > Mod.Carried ? latest : null;
        Say(uninstall ? "Removing..." : from != null ? "Downloading version " + from.Ver + "..." : "Installing...", Look.Dim);
        ShowState();
        try {
            string rt = idRt, vo = idVo;
            await Task.Run(() => { if (uninstall) Mod.Uninstall(dir); else Mod.Install(dir, from, rt, vo); });
            Say(uninstall ? "Removed. Lone Echo is back to normal." : "Done! Start Lone Echo and click MULTIPLAYER in the main menu.\nOne of you hosts, the other one joins with the code.", Look.Teal);
        } catch (UnauthorizedAccessException) {
            if (!Program.Admin && !Program.Auto) {
                Say("Windows needs your OK to change that folder. Say yes, then press the button again in the new window.", Look.Amber);
                try {
                    Process.Start(new ProcessStartInfo(Application.ExecutablePath, "\"/game:" + dir + "\"") { Verb = "runas", UseShellExecute = true });
                    Close();
                    return;
                } catch (System.ComponentModel.Win32Exception) { }
            }
            Say("Windows didn't allow changes in that folder. Nothing was installed.", Look.Amber);
        } catch (WebException) {
            Say("The download didn't work. Check your internet and try again. Nothing was changed.", Look.Amber);
        } catch (IOException) {
            Say("Another program is using the mod's files. Close Lone Echo and try again. Nothing was changed.", Look.Amber);
        } catch (Exception e) { Say(e.Message, Look.Amber); }
        busy = false;
        ShowState();
    }
    async void Browse() {
        using (OpenFileDialog d = new OpenFileDialog { Title = "Find loneecho.exe", Filter = "Lone Echo|loneecho.exe" }) {
            if (d.ShowDialog(this) != DialogResult.OK) return;
            path.Text = Path.GetDirectoryName(d.FileName);
            LoadIds();
            Say("", Look.Dim);
            await Check();
        }
    }
    void EditIds() {
        using (IdDialog d = new IdDialog(idRt, idVo)) {
            if (d.ShowDialog(this) != DialogResult.OK) return;
            idRt = d.Rt.Text.Trim(); idVo = d.Vo.Text.Trim();
            Say("App IDs are saved when you press " + go.Text + ".", Look.Teal);
            ShowState();
        }
    }
    protected override async void OnShown(EventArgs e) {
        base.OnShown(e);
        await Check();
#if TEST
        string auto = Environment.GetEnvironmentVariable("LEMP_AUTO"), shot = Environment.GetEnvironmentVariable("LEMP_SHOT");
        if (shot != null) Shot(shot + "_1.png");
        if (auto == "install") go.PerformClick();
        if (auto == "uninstall") remove.PerformClick();
        while (busy) await Task.Delay(50);
        if (shot != null) { await Task.Delay(100); Shot(shot + "_2.png"); }
        Console.WriteLine("installed=[{0}] newest=[{1}] online=[{2}] button=[{3}] message=[{4}]", inst.Text, upd.Text, online.Text, go.Text, msg.Text.Replace("\n", " / "));
        if (auto != null) Close();
#endif
    }
#if TEST
    void Shot(string f) { using (Bitmap b = new Bitmap(Width, Height)) { DrawToBitmap(b, new Rectangle(0, 0, Width, Height)); b.Save(f); } }
#endif
}

static class Program {
    public static bool Admin, Auto = false;
    [DllImport("user32")] static extern bool SetProcessDPIAware();
    [STAThread]
    static void Main(string[] args) {
        SetProcessDPIAware();
        using (System.Security.Principal.WindowsIdentity id = System.Security.Principal.WindowsIdentity.GetCurrent())
            Admin = new System.Security.Principal.WindowsPrincipal(id).IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator);
#if TEST
        Auto = Environment.GetEnvironmentVariable("LEMP_AUTO") != null;
#endif
        string dir = "";
        foreach (string a in args) if (a.StartsWith("/game:")) dir = a.Substring(6);
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.Run(new SetupForm(dir));
    }
}
