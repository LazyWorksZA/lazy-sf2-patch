using System.Diagnostics;
using Xunit;

namespace LazyWorks.SF2Patch.Manager.Tests;

public sealed class ModInstallerTests : IDisposable
{
    readonly string _root = Path.Combine(Path.GetTempPath(), "lsf2t-" + Guid.NewGuid().ToString("N")[..8]);

    public ModInstallerTests() => Directory.CreateDirectory(_root);

    public void Dispose()
    {
        // Remove junctions first so the recursive delete cannot follow them.
        foreach (string d in Directory.GetDirectories(_root))
            if (new DirectoryInfo(d).Attributes.HasFlag(FileAttributes.ReparsePoint)) Directory.Delete(d);
        try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
    }

    string MakeGameDir()
    {
        string dir = Path.Combine(_root, "game");
        Directory.CreateDirectory(dir);
        File.WriteAllText(Path.Combine(dir, "winmm.dll"), "dll");
        File.WriteAllText(Path.Combine(dir, "lazysf2.log"), "log");
        File.WriteAllText(Path.Combine(dir, "other.txt"), "other");
        File.WriteAllLines(Path.Combine(dir, ModInstaller.ManifestName),
            ["winmm.dll", "C:evil.dll", @"..\x", @"sub\winmm.dll", "winmm.dll:ads", " LAZYSF2.LOG ", "other.txt"]);
        return dir;
    }

    string Exporter(string content = "exp")
    {
        string p = Path.Combine(_root, "payload-exporter.dll");
        File.WriteAllText(p, content);
        return p;
    }

    string MakeIni(string body, bool bom = true)
    {
        string ini = Path.Combine(_root, "Options.ini");
        File.WriteAllBytes(ini, (bom ? new System.Text.UnicodeEncoding(false, true) : new System.Text.UnicodeEncoding(false, false))
            .GetPreamble().Concat(new System.Text.UnicodeEncoding(false, false).GetBytes(body)).ToArray());
        return ini;
    }

    static string ReadIni(string ini) => System.Text.Encoding.Unicode.GetString(File.ReadAllBytes(ini)).TrimStart('\uFEFF');

    string MakeJunction(string target) => MakeJunctionAt(Path.Combine(_root, "junction"), target);

    string MakeJunctionAt(string link, string target)
    {
        using var p = Process.Start(new ProcessStartInfo("cmd.exe", $"/c mklink /J \"{link}\" \"{target}\"")
            { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true })!;
        p.StandardOutput.ReadToEnd();
        p.WaitForExit();
        Assert.True(Directory.Exists(link), "mklink /J failed");
        return link;
    }

    [Fact]
    public void InstalledFiles_returns_only_allow_listed_names()
    {
        string dir = MakeGameDir();
        var files = ModInstaller.InstalledFiles(dir).Select(f => Path.GetFileName(f)!).Order().ToArray();
        Assert.Equal(["lazysf2.log", "winmm.dll"], files);
    }

    [Fact]
    public void Uninstall_deletes_listed_files_and_keeps_others()
    {
        string dir = MakeGameDir();
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir));
        Assert.False(File.Exists(Path.Combine(dir, "winmm.dll")));
        Assert.False(File.Exists(Path.Combine(dir, "lazysf2.log")));
        Assert.True(File.Exists(Path.Combine(dir, "other.txt")));
    }

    [Fact]
    public void Junctioned_game_folder_is_refused()
    {
        string dir = MakeGameDir();
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        string link = MakeJunction(dir);

        Assert.True(ModInstaller.HasReparsePoint(link));
        Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(link, payload, Exporter()));
        Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Uninstall(link));
        Assert.Equal("dll", File.ReadAllText(Path.Combine(dir, "winmm.dll")));
        Assert.True(File.Exists(Path.Combine(dir, "lazysf2.log")));
    }

    [Fact]
    public void Junctioned_parent_is_refused()
    {
        string dir = MakeGameDir();
        string link = MakeJunction(_root);
        string viaLink = Path.Combine(link, "game");
        Assert.True(ModInstaller.HasReparsePoint(viaLink));
        Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Uninstall(viaLink));
        Assert.True(File.Exists(Path.Combine(dir, "winmm.dll")));
    }

    [Fact]
    public void Plain_folder_installs()
    {
        string dir = Path.Combine(_root, "fresh");
        Directory.CreateDirectory(dir);
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        Assert.False(ModInstaller.HasReparsePoint(dir));
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, Exporter()));
        Assert.Equal("new", File.ReadAllText(Path.Combine(dir, "winmm.dll")));
    }

    [Fact]
    public void Install_replaces_an_older_dll()
    {
        string dir = MakeGameDir();
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "newer");
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, Exporter()));
        Assert.Equal("newer", File.ReadAllText(Path.Combine(dir, "winmm.dll")));
        Assert.Contains("winmm.dll", File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)));
    }

    /// <summary>The scripts and the helper must remove each other's installs, so both lists hold the same files.</summary>
    [Fact]
    public void Installer_and_scripts_know_the_same_files()
    {
        string dir = Path.Combine(_root, "same");
        Directory.CreateDirectory(dir);
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, Exporter()));

        var start = new ProcessStartInfo("pwsh") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true };
        foreach (string a in new[] { "-NoProfile", "-Command", $". '{CommonScript()}'; $ManagedFiles" }) start.ArgumentList.Add(a);
        using var p = Process.Start(start)!;
        string[] scripts = p.StandardOutput.ReadToEnd().Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        p.WaitForExit();
        Assert.Equal(scripts.Order(StringComparer.Ordinal), File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)).Order(StringComparer.Ordinal));
    }

    static string CommonScript([System.Runtime.CompilerServices.CallerFilePath] string here = "") =>
        Path.GetFullPath(Path.Combine(Path.GetDirectoryName(here)!, "..", "..", "scripts", "common.ps1"));

    [Fact]
    public void Installer_takes_over_a_manual_install_and_uninstall_removes_all_of_it()
    {
        string dir = Path.Combine(_root, "manual");
        foreach (string sub in new[] { "Core", "Menu" }) Directory.CreateDirectory(Path.Combine(dir, sub));
        string[] zip = ["winmm.dll", @"Core\LazySF2PatchTacview.dll", @"Core\LazySF2PatchNet.dll", @"Menu\LazySF2PatchLobby.cat",
            "LazySF2Patch-README.txt", "LazySF2Patch-LICENSE.txt", "LazySF2Patch-THIRD_PARTY_NOTICES.txt", ModInstaller.ManifestName];
        foreach (string name in zip) File.WriteAllText(Path.Combine(dir, name), "from the zip");
        File.WriteAllLines(Path.Combine(dir, ModInstaller.ManifestName), zip);
        File.WriteAllText(Path.Combine(dir, "StrikeFighters2.exe"), "game");
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        File.WriteAllText(ini, "[System]\r\nNetworkLayerDLL=LazySF2PatchNet\r\n");
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "from the installer");

        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, payload, payload, payload));
        foreach (string name in zip[..4]) Assert.Equal("from the installer", File.ReadAllText(Path.Combine(dir, name)));
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir));
        Assert.Equal(["StrikeFighters2.exe", "StrikeFighters2.ini"],
            Directory.GetFiles(dir, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(dir, f)).Order().ToArray());
        Assert.Equal("[System]\r\nNetworkLayerDLL=\r\n", File.ReadAllText(ini));
    }

    [Fact]
    public void Install_with_dll_held_open_fails_without_asking_for_admin()
    {
        string dir = MakeGameDir();
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "newer");
        using (new FileStream(Path.Combine(dir, "winmm.dll"), FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter()));
        }
    }

    [Fact]
    public void Install_with_manifest_held_open_fails_and_keeps_the_old_dll()
    {
        string dir = MakeGameDir();
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "newer");
        string manifest = Path.Combine(dir, ModInstaller.ManifestName);
        using (new FileStream(manifest, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter()));
        }
        Assert.Equal("dll", File.ReadAllText(Path.Combine(dir, "winmm.dll")));
        Assert.True(File.Exists(manifest));
    }

    [Fact]
    public void ElevatedDeleteArgs_refuses_a_percent_in_the_path()
    {
        string dir = Path.Combine(_root, "g%PATH%ame");
        Directory.CreateDirectory(dir);
        File.WriteAllText(Path.Combine(dir, "winmm.dll"), "dll");
        File.WriteAllLines(Path.Combine(dir, ModInstaller.ManifestName), ["winmm.dll"]);
        Assert.Null(Program.ElevatedDeleteArgs(dir));
    }

    [Fact]
    public void ElevatedDeleteArgs_quotes_each_full_path()
    {
        string dir = MakeGameDir();
        File.WriteAllLines(Path.Combine(dir, ModInstaller.ManifestName), ["winmm.dll", "lazysf2.log", ModInstaller.ManifestName]);
        string? args = Program.ElevatedDeleteArgs(dir);
        Assert.NotNull(args);
        Assert.StartsWith("/c del /f /q ", args);
        Assert.Contains($"\"{Path.Combine(dir, "winmm.dll")}\"", args);
        Assert.Contains($"\"{Path.Combine(dir, ModInstaller.ManifestName)}\"", args);
        Assert.Contains($"\"{Path.Combine(dir, "lazysf2.log")}\"", args);
    }

    const string CoreDll = @"Core\LazySF2PatchTacview.dll";

    [Fact]
    public void Install_writes_core_dll()
    {
        string dir = Path.Combine(_root, "fresh");
        Directory.CreateDirectory(dir);
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, Exporter("exp1")));
        Assert.Equal("exp1", File.ReadAllText(Path.Combine(dir, CoreDll)));
        Assert.Contains(CoreDll, File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.Contains("lazysf2-tacview.log", File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.Contains("lazysf2-net.log", File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)));
        // A second install replaces it.
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, payload, Exporter("exp2")));
        Assert.Equal("exp2", File.ReadAllText(Path.Combine(dir, CoreDll)));
    }

    [Fact]
    public void InstalledFiles_accepts_core_dll_only_in_core()
    {
        string dir = MakeGameDir();
        Directory.CreateDirectory(Path.Combine(dir, "Core"));
        File.WriteAllText(Path.Combine(dir, CoreDll), "x");
        File.WriteAllText(Path.Combine(dir, "lazysf2-tacview.log"), "x");
        File.AppendAllLines(Path.Combine(dir, ModInstaller.ManifestName), [CoreDll.ToUpperInvariant(), "lazysf2-tacview.log"]);
        var files = ModInstaller.InstalledFiles(dir).Select(f => Path.GetRelativePath(dir, f)).Order(StringComparer.OrdinalIgnoreCase).ToArray();
        Assert.Equal(["Core\\LazySF2PatchTacview.dll", "lazysf2-tacview.log", "lazysf2.log", "winmm.dll"], files);
    }

    [Fact]
    public void InstalledFiles_rejects_other_subfolder_paths()
    {
        string dir = MakeGameDir();
        foreach (string sub in new[] { "Other", @"Core\sub", "Objects" })
        {
            Directory.CreateDirectory(Path.Combine(dir, sub));
            File.WriteAllText(Path.Combine(dir, sub, "LazySF2PatchTacview.dll"), "x");
        }
        File.WriteAllText(Path.Combine(dir, "Core", "winmm.dll"), "x");
        File.WriteAllText(Path.Combine(dir, "LazySF2PatchTacview.dll"), "x");
        File.WriteAllLines(Path.Combine(dir, ModInstaller.ManifestName),
            [@"Other\LazySF2PatchTacview.dll", @"Core\sub\LazySF2PatchTacview.dll", @"Core\winmm.dll", @"Core/LazySF2PatchTacview.dll",
             @"..\Core\LazySF2PatchTacview.dll", @"Core\..\Core\LazySF2PatchTacview.dll", @"Core\\LazySF2PatchTacview.dll",
             @"C:\Core\LazySF2PatchTacview.dll", "LazySF2PatchTacview.dll", @"Core\LazySF2PatchTacview.dll:ads", @"Core\"]);
        Assert.Empty(ModInstaller.InstalledFiles(dir));
    }

    [Fact]
    public void Core_folder_junction_is_refused()
    {
        string dir = MakeGameDir();
        string elsewhere = Path.Combine(_root, "elsewhere");
        Directory.CreateDirectory(elsewhere);
        File.WriteAllText(Path.Combine(elsewhere, "LazySF2PatchTacview.dll"), "keep");
        string link = MakeJunction(elsewhere);
        Directory.Move(link, Path.Combine(dir, "Core"));
        Assert.True(ModInstaller.HasReparsePoint(dir));
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter()));
        Assert.Equal("keep", File.ReadAllText(Path.Combine(elsewhere, "LazySF2PatchTacview.dll")));
        Directory.Delete(Path.Combine(dir, "Core"));  // the link only, so the cleanup cannot follow it
    }

    const string IniWithKey = "[Other]\r\nExporterDLL=keepme\r\n[MotionExporter]\r\nFoo=1\r\nExporterDLL=LazySF2PatchTacview\r\nBar=2\r\n";

    [Fact]
    public void Uninstall_clears_our_key()
    {
        string dir = MakeGameDir();
        string ini = MakeIni(IniWithKey);
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir, ini, _ => { }));
        Assert.Equal(IniWithKey.Replace("ExporterDLL=LazySF2PatchTacview", "ExporterDLL="), ReadIni(ini));
        var bytes = File.ReadAllBytes(ini);
        Assert.Equal(0xFF, bytes[0]);
        Assert.Equal(0xFE, bytes[1]);
    }

    [Theory]
    [InlineData("SimTools")]
    [InlineData("xLazySF2PatchTacview")]
    [InlineData("")]
    public void Uninstall_keeps_foreign_key(string value)
    {
        string dir = MakeGameDir();
        string body = $"[MotionExporter]\r\nExporterDLL={value}\r\n";
        string ini = MakeIni(body);
        byte[] before = File.ReadAllBytes(ini);
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir, ini, _ => { }));
        Assert.Equal(before, File.ReadAllBytes(ini));
    }

    [Fact]
    public void uninstall_key_readonly_file()
    {
        string dir = MakeGameDir();
        string ini = MakeIni(IniWithKey);
        byte[] before = File.ReadAllBytes(ini);
        File.SetAttributes(ini, FileAttributes.ReadOnly);
        try
        {
            var log = new List<string>();
            Assert.Equal(ModInstaller.KeyResult.Failed, ModInstaller.ClearExporterKey(ini, log.Add));
            Assert.NotEmpty(log);
            Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir, ini, _ => { }));  // files still removed, no throw
            Assert.False(File.Exists(Path.Combine(dir, "winmm.dll")));
            Assert.Equal(before, File.ReadAllBytes(ini));
        }
        finally { File.SetAttributes(ini, FileAttributes.Normal); }
    }

    [Fact]
    public void ClearExporterKey_missing_file_is_not_an_error()
    {
        Assert.Equal(ModInstaller.KeyResult.NotFound, ModInstaller.ClearExporterKey(Path.Combine(_root, "none.ini"), _ => { }));
    }

    [Fact]
    public void GetState_is_outdated_when_exporter_dll_is_missing()
    {
        string dir = MakeGameDir();
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "dll");
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, payload, Exporter("exp")));
        Directory.CreateDirectory(Path.Combine(dir, "Core"));
        File.WriteAllText(Path.Combine(dir, CoreDll), "other");
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, payload, Exporter("exp")));
        File.WriteAllText(Path.Combine(dir, CoreDll), "exp");
        Assert.Equal(ModInstaller.State.Installed, ModInstaller.GetState(dir, payload, Exporter("exp")));
    }

    [Theory]
    [InlineData("LazySF2PatchTacview", true)]
    [InlineData("lazysf2patchtacview.DLL", true)]
    [InlineData(@"C:\x\LazySF2PatchTacview.dll", true)]
    [InlineData(" LazySF2PatchTacview ", true)]
    [InlineData("C:/x/LazySF2PatchTacview", true)]
    [InlineData("SimTools", false)]
    [InlineData("xLazySF2PatchTacview", false)]
    [InlineData("LazySF2PatchTacview.dllx", false)]
    [InlineData("LazySF2PatchTacview.exe", false)]
    [InlineData("", false)]
    [InlineData("   ", false)]
    public void ExporterKeyIsOurs_matches_the_cpp_rule(string value, bool expected)
    {
        Assert.Equal(expected, ModInstaller.ExporterKeyIsOurs(value));
    }

    [Fact]
    public void Core_swapped_for_junction_after_the_check_writes_and_deletes_nothing_elsewhere()
    {
        string dir = Path.Combine(_root, "race");
        Directory.CreateDirectory(Path.Combine(dir, "Core"));
        string elsewhere = Path.Combine(_root, "elsewhere2");
        Directory.CreateDirectory(elsewhere);
        File.WriteAllText(Path.Combine(elsewhere, "LazySF2PatchTacview.dll"), "keep");
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        string core = Path.Combine(dir, "Core");
        ModInstaller.BeforeCoreWrite = d =>
        {
            if (!d.StartsWith(dir, StringComparison.OrdinalIgnoreCase)) return;
            Directory.Delete(core);
            MakeJunctionAt(core, elsewhere);
        };
        try
        {
            Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter("evil")));
        }
        finally
        {
            ModInstaller.BeforeCoreWrite = null;
            if (Directory.Exists(core) && new DirectoryInfo(core).Attributes.HasFlag(FileAttributes.ReparsePoint)) Directory.Delete(core);
        }
        Assert.Equal("keep", File.ReadAllText(Path.Combine(elsewhere, "LazySF2PatchTacview.dll")));
        Assert.Single(Directory.GetFileSystemEntries(elsewhere));
    }

    [Fact]
    public void Core_swapped_for_junction_with_no_existing_file_leaves_the_target_empty()
    {
        string dir = Path.Combine(_root, "race2");
        Directory.CreateDirectory(Path.Combine(dir, "Core"));
        string elsewhere = Path.Combine(_root, "elsewhere3");
        Directory.CreateDirectory(elsewhere);
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        string core = Path.Combine(dir, "Core");
        ModInstaller.BeforeCoreWrite = d =>
        {
            if (!d.StartsWith(dir, StringComparison.OrdinalIgnoreCase)) return;
            Directory.Delete(core);
            MakeJunctionAt(core, elsewhere);
        };
        try { Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter("evil"))); }
        finally
        {
            ModInstaller.BeforeCoreWrite = null;
            if (Directory.Exists(core) && new DirectoryInfo(core).Attributes.HasFlag(FileAttributes.ReparsePoint)) Directory.Delete(core);
        }
        Assert.Empty(Directory.GetFileSystemEntries(elsewhere));
    }

    [Fact]
    public void Game_folder_swapped_for_junction_after_the_check_is_refused_and_logged()
    {
        string dir = Path.Combine(_root, "race3");
        Directory.CreateDirectory(dir);
        string elsewhere = Path.Combine(_root, "elsewhere4");
        Directory.CreateDirectory(elsewhere);
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllText(payload, "new");
        var log = new List<string>();
        ModInstaller.LogSink = log.Add;
        ModInstaller.BeforeResolve = d =>
        {
            if (!d.Equals(dir, StringComparison.OrdinalIgnoreCase)) return;
            Directory.Delete(dir);
            MakeJunctionAt(dir, elsewhere);
        };
        try { Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, payload, Exporter("evil"))); }
        finally
        {
            ModInstaller.BeforeResolve = null;
            ModInstaller.LogSink = _ => { };
            if (Directory.Exists(dir) && new DirectoryInfo(dir).Attributes.HasFlag(FileAttributes.ReparsePoint)) Directory.Delete(dir);
        }
        Assert.Empty(Directory.GetFileSystemEntries(elsewhere));
        Assert.Contains(log, l => l.Contains("final path") && l.Contains("differs from"));
    }

    // --- Netcode DLL: Core file, lobby archive and [System] NetworkLayerDLL in StrikeFighters2.ini ---

    const string StockGameIni = "[System]\r\nMessageSystemDLL=Msg\r\nNetworkLayerDLL=\r\nFaderDLL=Fader\r\n";

    string NetGame(string ini = StockGameIni)
    {
        string dir = Path.Combine(_root, "netgame");
        Directory.CreateDirectory(Path.Combine(dir, "Core"));
        Directory.CreateDirectory(Path.Combine(dir, "Menu"));
        File.WriteAllBytes(Path.Combine(dir, "StrikeFighters2.ini"),
            System.Text.Encoding.Unicode.GetPreamble().Concat(System.Text.Encoding.Unicode.GetBytes(ini)).ToArray());
        return dir;
    }

    string Payload(string name, string content)
    {
        string p = Path.Combine(_root, name);
        File.WriteAllText(p, content);
        return p;
    }

    static string GameIniOf(string dir) => ReadIni(Path.Combine(dir, "StrikeFighters2.ini"));

    [Fact]
    public void Install_copies_the_net_dll_and_cat_and_sets_the_key()
    {
        string dir = NetGame();
        var log = new List<string>();
        var old = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        try
        {
            Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat")));
        }
        finally { ModInstaller.LogSink = old; }
        Assert.Equal("net", File.ReadAllText(Path.Combine(dir, "Core", "LazySF2PatchNet.dll")));
        Assert.Equal("cat", File.ReadAllText(Path.Combine(dir, "Menu", "LazySF2PatchLobby.cat")));
        string[] manifest = File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName));
        Assert.Contains(@"Core\LazySF2PatchNet.dll", manifest);
        Assert.Contains(@"Menu\LazySF2PatchLobby.cat", manifest);
        Assert.Equal(StockGameIni.Replace("NetworkLayerDLL=", "NetworkLayerDLL=LazySF2PatchNet"), GameIniOf(dir));
    }

    [Fact]
    public void Install_without_the_cat_payload_fails_before_changing_anything()
    {
        string dir = NetGame();
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        byte[] iniBefore = File.ReadAllBytes(ini);
        var log = new List<string>();
        var old = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        try
        {
            Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Path.Combine(_root, "none.cat")));
            Assert.Equal(ModInstaller.Result.Failed, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), null));
        }
        finally { ModInstaller.LogSink = old; }
        Assert.Contains(log, l => l.Contains("LazySF2PatchLobby.cat"));
        Assert.False(File.Exists(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.False(File.Exists(Path.Combine(dir, "winmm.dll")));
        Assert.False(File.Exists(Path.Combine(dir, "Core", "LazySF2PatchNet.dll")));
        Assert.Equal(iniBefore, File.ReadAllBytes(ini));
    }

    [Fact]
    public void GetState_compares_the_lobby_cat()
    {
        string dir = NetGame();
        string w = Payload("w.dll", "w"), n = Payload("n.dll", "net"), exp = Exporter();
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, w, exp, n, Payload("l.cat", "cat")));
        Assert.Equal(ModInstaller.State.Installed, ModInstaller.GetState(dir, w, exp, n, Payload("l.cat", "cat")));
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, w, exp, n, Payload("l2.cat", "newer")));
        File.Delete(Path.Combine(dir, "Menu", "LazySF2PatchLobby.cat"));
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, w, exp, n, Payload("l.cat", "cat")));
    }

    [Fact]
    public void Install_keeps_a_foreign_key_and_logs_multiplayer_off()
    {
        string dir = NetGame(StockGameIni.Replace("NetworkLayerDLL=", "NetworkLayerDLL=OtherNet"));
        string before = GameIniOf(dir);
        var log = new List<string>();
        var old = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        try
        {
            Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat")));
        }
        finally { ModInstaller.LogSink = old; }
        Assert.Equal(before, GameIniOf(dir));
        Assert.Contains(log, l => l.Contains("multiplayer off"));
    }

    [Fact]
    public void Uninstall_removes_the_files_and_restores_the_stock_ini_bytes()
    {
        string dir = NetGame();
        byte[] stock = File.ReadAllBytes(Path.Combine(dir, "StrikeFighters2.ini"));
        ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat"));
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir, null, null));
        Assert.False(File.Exists(Path.Combine(dir, "Core", "LazySF2PatchNet.dll")));
        Assert.False(File.Exists(Path.Combine(dir, "Menu", "LazySF2PatchLobby.cat")));
        Assert.False(File.Exists(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.Equal(stock, File.ReadAllBytes(Path.Combine(dir, "StrikeFighters2.ini")));
    }

    [Fact]
    public void Uninstall_leaves_a_foreign_key()
    {
        string dir = NetGame();
        ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat"));
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        File.WriteAllBytes(ini, System.Text.Encoding.Unicode.GetPreamble().Concat(System.Text.Encoding.Unicode.GetBytes(StockGameIni.Replace("NetworkLayerDLL=", "NetworkLayerDLL=OtherNet"))).ToArray());
        string before = GameIniOf(dir);
        ModInstaller.Uninstall(dir, null, null);
        Assert.Equal(before, GameIniOf(dir));
    }

    // --- StrikeFighters2.ini is edited in place through one handle, never deleted ---

    static string Sddl(string path) => new FileInfo(path).GetAccessControl().GetSecurityDescriptorSddlForm(System.Security.AccessControl.AccessControlSections.Access);

    [Fact]
    public void Network_key_edit_keeps_creation_time_attributes_acl_and_the_other_bytes()
    {
        string dir = NetGame();
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        var fi = new FileInfo(ini);
        var sec = fi.GetAccessControl();
        sec.AddAccessRule(new System.Security.AccessControl.FileSystemAccessRule(
            new System.Security.Principal.SecurityIdentifier(System.Security.Principal.WellKnownSidType.BuiltinGuestsSid, null),
            System.Security.AccessControl.FileSystemRights.ReadData, System.Security.AccessControl.AccessControlType.Allow));
        fi.SetAccessControl(sec);
        File.SetAttributes(ini, FileAttributes.Hidden | FileAttributes.Archive);
        File.SetCreationTimeUtc(ini, new DateTime(2013, 7, 1, 12, 0, 0, DateTimeKind.Utc));
        string aclBefore = Sddl(ini);
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat")));
        Assert.Equal(StockGameIni.Replace("NetworkLayerDLL=", "NetworkLayerDLL=LazySF2PatchNet"), GameIniOf(dir));
        Assert.Equal(new DateTime(2013, 7, 1, 12, 0, 0, DateTimeKind.Utc), File.GetCreationTimeUtc(ini));
        Assert.True(File.GetAttributes(ini).HasFlag(FileAttributes.Hidden));
        Assert.Equal(aclBefore, Sddl(ini));
        ModInstaller.Uninstall(dir, null, null);
        Assert.Equal(StockGameIni, GameIniOf(dir));
        Assert.Equal(new DateTime(2013, 7, 1, 12, 0, 0, DateTimeKind.Utc), File.GetCreationTimeUtc(ini));
        Assert.True(File.GetAttributes(ini).HasFlag(FileAttributes.Hidden));
        Assert.Equal(aclBefore, Sddl(ini));
    }

    [Theory]
    [InlineData("extend")]
    [InlineData("write")]
    [InlineData("flush")]
    public void A_failing_ini_write_leaves_the_old_content_and_says_so(string failAt)
    {
        string dir = NetGame();
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        byte[] before = File.ReadAllBytes(ini);
        var log = new List<string>();
        var oldSink = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        ModInstaller.InPlaceStep = step => { if (step == failAt) throw new IOException("disk full"); };
        try
        {
            Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat")));
        }
        finally { ModInstaller.LogSink = oldSink; ModInstaller.InPlaceStep = null; }
        Assert.Equal(before, File.ReadAllBytes(ini));
        Assert.Contains(log, l => l.Contains("could not set NetworkLayerDLL") || l.Contains("could not write"));
    }

    [Fact]
    public void A_failing_ini_write_when_the_file_shrinks_leaves_the_old_content()
    {
        string dir = NetGame(StockGameIni.Replace("NetworkLayerDLL=", "NetworkLayerDLL=LazySF2PatchNet"));
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        byte[] before = File.ReadAllBytes(ini);
        ModInstaller.InPlaceStep = step => { if (step == "flush") throw new IOException("disk full"); };
        try { ModInstaller.Uninstall(dir, null, null); }
        finally { ModInstaller.InPlaceStep = null; }
        Assert.Equal(before, File.ReadAllBytes(ini));
    }

    [Fact]
    public void EditInPlace_refuses_a_file_whose_real_parent_is_not_the_expected_folder()
    {
        string dir = NetGame();
        string other = Path.Combine(_root, "other");
        Directory.CreateDirectory(other);
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        byte[] before = File.ReadAllBytes(ini);
        var log = new List<string>();
        var r = ModInstaller.EditInPlace(ini, other, b => [1, 2, 3], log.Add);
        Assert.Equal(ModInstaller.EditResult.Refused, r);
        Assert.Equal(before, File.ReadAllBytes(ini));
    }

    [Fact]
    public void EditInPlace_refuses_a_link_at_the_files_own_name()
    {
        string dir = NetGame();
        string target = Path.Combine(_root, "target.ini");
        File.WriteAllText(target, "target");
        string link = Path.Combine(dir, "link.ini");
        try { File.CreateSymbolicLink(link, target); }
        catch (Exception e) when (e is UnauthorizedAccessException or IOException) { return; }  // no symlink right on this machine
        var r = ModInstaller.EditInPlace(link, dir, b => [1, 2, 3], _ => { });
        Assert.Equal(ModInstaller.EditResult.Refused, r);
        Assert.Equal("target", File.ReadAllText(target));
    }

    [Fact]
    public void EditInPlace_refuses_a_file_inside_a_linked_folder()
    {
        string dir = NetGame();
        string elsewhere = Path.Combine(_root, "elsewhere");
        Directory.CreateDirectory(elsewhere);
        File.WriteAllText(Path.Combine(elsewhere, "StrikeFighters2.ini"), "x");
        string link = MakeJunctionAt(Path.Combine(_root, "viajunction"), elsewhere);
        var r = ModInstaller.EditInPlace(Path.Combine(link, "StrikeFighters2.ini"), dir, b => [1], _ => { });
        Assert.Equal(ModInstaller.EditResult.Refused, r);
        Assert.Equal("x", File.ReadAllText(Path.Combine(elsewhere, "StrikeFighters2.ini")));
    }

    [Fact]
    public void A_read_only_ini_is_left_alone_and_logged()
    {
        string dir = NetGame();
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        File.SetAttributes(ini, FileAttributes.ReadOnly);
        byte[] before = File.ReadAllBytes(ini);
        var log = new List<string>();
        var old = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        try { Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat"))); }
        finally { ModInstaller.LogSink = old; File.SetAttributes(ini, FileAttributes.Normal); }
        Assert.Equal(before, File.ReadAllBytes(ini));
        Assert.Contains(log, l => l.Contains("multiplayer off"));
    }

    [Fact]
    public void EditInPlace_returns_unchanged_when_the_transform_has_nothing_to_write()
    {
        string dir = NetGame();
        string ini = Path.Combine(dir, "StrikeFighters2.ini");
        Assert.Equal(ModInstaller.EditResult.Unchanged, ModInstaller.EditInPlace(ini, dir, b => null, _ => { }));
    }

    const string ProxyMarker = "proxy: forwarded %d/%d winmm exports";

    static byte[] FakeDll(bool pe = true, bool proxy = true, bool logName = true, int size = 512)
    {
        var b = new byte[size];
        if (pe)
        {
            b[0] = (byte)'M'; b[1] = (byte)'Z';
            b[0x3C] = 0x40;
            "PE\0\0"u8.CopyTo(b.AsSpan(0x40));
        }
        if (proxy) System.Text.Encoding.ASCII.GetBytes(ProxyMarker).CopyTo(b, 0x80);
        if (logName) System.Text.Encoding.Unicode.GetBytes("lazysf2.log").CopyTo(b, 0x100);
        return b;
    }

    /// <summary>A game folder with a hand-copied winmm.dll: no manifest.</summary>
    string HandCopied(byte[] dll, string name = "hand")
    {
        string dir = Path.Combine(_root, name);
        Directory.CreateDirectory(dir);
        File.WriteAllBytes(Path.Combine(dir, "winmm.dll"), dll);
        return dir;
    }

    static (ModInstaller.Result, List<string>) InstallLogged(Func<ModInstaller.Result> install)
    {
        var log = new List<string>();
        var old = ModInstaller.LogSink; ModInstaller.LogSink = log.Add;
        try { return (install(), log); }
        finally { ModInstaller.LogSink = old; }
    }

    void AssertForeign(string dir)
    {
        string dll = Path.Combine(dir, "winmm.dll");
        byte[] before = File.ReadAllBytes(dll);
        string payload = Payload("payload.dll", "new"), exporter = Exporter();
        Assert.False(ModInstaller.IsOurDll(dll));
        Assert.Equal(ModInstaller.State.Foreign, ModInstaller.GetState(dir, payload, exporter));
        var (r, log) = InstallLogged(() => ModInstaller.Install(dir, payload, exporter));
        Assert.Equal(ModInstaller.Result.Foreign, r);
        Assert.Equal(before, File.ReadAllBytes(dll));
        Assert.False(File.Exists(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.Contains(log, l => l.Contains(dll) && l.Contains("NOT installed"));
    }

    [Fact]
    public void A_hand_copied_dll_of_ours_is_replaced()
    {
        string dir = HandCopied(FakeDll());
        string payload = Payload("payload.dll", "new"), exporter = Exporter();
        Assert.True(ModInstaller.IsOurDll(Path.Combine(dir, "winmm.dll")));
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, payload, exporter));
        var (r, log) = InstallLogged(() => ModInstaller.Install(dir, payload, exporter));
        Assert.Equal(ModInstaller.Result.Ok, r);
        Assert.Equal("new", File.ReadAllText(Path.Combine(dir, "winmm.dll")));
        Assert.Contains("winmm.dll", File.ReadAllLines(Path.Combine(dir, ModInstaller.ManifestName)));
        Assert.Equal(ModInstaller.State.Installed, ModInstaller.GetState(dir, payload, exporter));
        Assert.Single(log, l => l == "install: winmm.dll without a manifest is an earlier Lazy SF2 Patch, replaced");
    }

    [Fact]
    public void A_hand_copy_equal_to_the_payload_still_reads_as_outdated()
    {
        string dir = HandCopied(FakeDll());
        string payload = Path.Combine(_root, "payload.dll");
        File.WriteAllBytes(payload, FakeDll());
        File.Copy(Exporter(), Path.Combine(Directory.CreateDirectory(Path.Combine(dir, "Core")).FullName, "LazySF2PatchTacview.dll"));
        Assert.Equal(ModInstaller.State.Outdated, ModInstaller.GetState(dir, payload, Exporter()));
    }

    [Fact]
    public void A_foreign_pe_is_left_alone() => AssertForeign(HandCopied(FakeDll(proxy: false, logName: false)));

    [Theory]
    [InlineData(true, false)]
    [InlineData(false, true)]
    public void One_marker_only_is_foreign(bool proxy, bool logName) => AssertForeign(HandCopied(FakeDll(proxy: proxy, logName: logName)));

    [Fact]
    public void Markers_without_a_pe_header_are_foreign() => AssertForeign(HandCopied(FakeDll(pe: false)));

    [Fact]
    public void A_pe_offset_outside_the_file_is_foreign()
    {
        byte[] b = FakeDll();
        b[0x3C] = 0xFF; b[0x3D] = 0xFF; b[0x3E] = 0xFF; b[0x3F] = 0xFF;
        AssertForeign(HandCopied(b));
    }

    [Fact]
    public void A_too_large_file_is_foreign() => AssertForeign(HandCopied(FakeDll(size: 32 * 1024 * 1024 + 1)));

    [Fact]
    public void An_unreadable_file_is_not_ours()
    {
        string dir = HandCopied(FakeDll());
        string dll = Path.Combine(dir, "winmm.dll");
        using (new FileStream(dll, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Assert.False(ModInstaller.IsOurDll(dll));
            Assert.Equal(ModInstaller.State.Foreign, ModInstaller.GetState(dir, Payload("payload.dll", "new"), Exporter()));
            Assert.Equal(ModInstaller.Result.Foreign, ModInstaller.Install(dir, Payload("payload.dll", "new"), Exporter()));
        }
        Assert.Equal(FakeDll(), File.ReadAllBytes(dll));
    }

    [Fact]
    public void A_link_is_not_ours()
    {
        string dir = Path.Combine(_root, "linked");
        Directory.CreateDirectory(dir);
        string target = Path.Combine(_root, "target.dll");
        File.WriteAllBytes(target, FakeDll());
        string link = Path.Combine(dir, "winmm.dll");
        // Needs Developer Mode or admin rights; without them there is no file link to test.
        try { File.CreateSymbolicLink(link, target); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return; }
        Assert.False(ModInstaller.IsOurDll(link));
        Assert.Equal(ModInstaller.State.Foreign, ModInstaller.GetState(dir, Payload("payload.dll", "new"), Exporter()));
        Assert.NotEqual(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("payload.dll", "new"), Exporter()));
        Assert.Equal(FakeDll(), File.ReadAllBytes(target));
    }

    [Fact]
    public void A_dll_swapped_after_the_check_is_left_alone_and_no_manifest_is_written()
    {
        string dir = HandCopied(FakeDll());
        string dll = Path.Combine(dir, "winmm.dll");
        ModInstaller.BeforeResolve = _ => File.WriteAllText(dll, "another mod");
        try { Assert.Equal(ModInstaller.Result.Foreign, ModInstaller.Install(dir, Payload("payload.dll", "new"), Exporter())); }
        finally { ModInstaller.BeforeResolve = null; }
        Assert.Equal("another mod", File.ReadAllText(dll));
        Assert.False(File.Exists(Path.Combine(dir, ModInstaller.ManifestName)));
    }

    [Fact]
    public void Install_over_a_hand_copy_then_uninstall_removes_everything()
    {
        string dir = NetGame();
        File.WriteAllBytes(Path.Combine(dir, "winmm.dll"), FakeDll());
        File.Delete(Path.Combine(dir, ModInstaller.ManifestName));
        byte[] ini = File.ReadAllBytes(Path.Combine(dir, "StrikeFighters2.ini"));
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Install(dir, Payload("w.dll", "w"), Exporter(), Payload("n.dll", "net"), Payload("l.cat", "cat")));
        Assert.Equal(ModInstaller.Result.Ok, ModInstaller.Uninstall(dir));
        foreach (string f in new[] { "winmm.dll", ModInstaller.ManifestName, @"Core\LazySF2PatchTacview.dll", @"Core\LazySF2PatchNet.dll", @"Menu\LazySF2PatchLobby.cat" })
            Assert.False(File.Exists(Path.Combine(dir, f)), f);
        Assert.Equal(ini, File.ReadAllBytes(Path.Combine(dir, "StrikeFighters2.ini")));
    }
}
