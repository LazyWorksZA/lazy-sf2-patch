using System.Buffers.Binary;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32.SafeHandles;

namespace LazyWorks.SF2Patch.Manager;

/// <summary>
/// Puts the mod into the Strike Fighters 2 folder and takes it out again, with the same rules as
/// scripts/install.ps1: every file the mod may create is listed in lazysf2.manifest.txt, and another
/// mod's winmm.dll is never overwritten. One of ours without a manifest (copied by hand) is replaced.
/// </summary>
public static class ModInstaller
{
    public const string ManifestName = "lazysf2.manifest.txt";
    public const string DllName = "winmm.dll";
    // lazysf2.ini held the mouse setting before it moved into the game's Options; it stays listed so
    // uninstall also removes one left by an older version.
    public const string ExporterRelPath = @"Core\LazySF2PatchTacview.dll";
    const string ExporterName = "LazySF2PatchTacview";
    public const string NetDllRelPath = @"Core\LazySF2PatchNet.dll";
    public const string LobbyCatRelPath = @"Menu\LazySF2PatchLobby.cat";
    const string NetDllName = "LazySF2PatchNet";
    const string GameIniName = "StrikeFighters2.ini";
    static readonly string[] ManagedFiles = [DllName, ExporterRelPath, NetDllRelPath, LobbyCatRelPath, "lazysf2.ini", "lazysf2.log", "lazysf2-tacview.log", "lazysf2-net.log",
        // These three come with a manual install (installer/build-manual-zip.ps1). Same list as scripts/common.ps1.
        "LazySF2Patch-README.txt", "LazySF2Patch-LICENSE.txt", "LazySF2Patch-THIRD_PARTY_NOTICES.txt", ManifestName];

    public enum State { GameNotFound, NotInstalled, Installed, Outdated, Foreign }
    public enum Result { Ok, AccessDenied, Foreign, GameNotFound, Failed }
    public enum KeyResult { Cleared, NotOurs, NotFound, Failed }

    /// <summary>The winmm.dll shipped with this version of the manager.</summary>
    public static string PayloadDll => Path.Combine(AppContext.BaseDirectory, "payload", DllName);

    /// <summary>The exporter DLL shipped with this version of the manager.</summary>
    public static string PayloadExporterDll => Path.Combine(AppContext.BaseDirectory, "payload", "LazySF2PatchTacview.dll");

    /// <summary>The netcode DLL shipped with this version of the manager.</summary>
    public static string PayloadNetDll => Path.Combine(AppContext.BaseDirectory, "payload", NetDllName + ".dll");

    /// <summary>The lobby archive shipped with this version of the manager.</summary>
    public static string PayloadLobbyCat => Path.Combine(AppContext.BaseDirectory, "payload", "LazySF2PatchLobby.cat");

    /// <summary>The current user's game Options.ini (Saved Games), or null if the folder is unknown.</summary>
    public static string? DefaultOptionsIni()
    {
        string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        return home.Length == 0 ? null : Path.Combine(home, "Saved Games", "ThirdWire", "StrikeFighters2", "Options.ini");
    }

    /// <summary>The game folder (see <see cref="GameLocator"/> for the places and their order), or null. Logs each place tried.</summary>
    public static string? FindGameDir(Action<string> log) => GameLocator.Find(new SystemGameEnvironment(), log);

    const int MaxDllSize = 32 * 1024 * 1024;
    // Both are in every released winmm.dll. The first is a narrow log format, the second the wide log file name.
    static readonly byte[] ProxyMarker = Encoding.ASCII.GetBytes("proxy: forwarded %d/%d winmm exports");
    static readonly byte[] LogNameMarker = Encoding.Unicode.GetBytes("lazysf2.log");

    /// <summary>
    /// True if the file is a PE image holding both of our DLL's markers (it has no version resource).
    /// A link, a file over 32 MB or one that cannot be read is not ours. Same rule as Test-OurDll in scripts/common.ps1.
    /// </summary>
    internal static bool IsOurDll(string path)
    {
        try
        {
            using var handle = Native.OpenForRead(path);
            return handle != null && IsOurDll(handle);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    static bool IsOurDll(SafeFileHandle handle)
    {
        if (Native.IsReparsePoint(handle)) return false;
        long length = RandomAccess.GetLength(handle);
        if (length < 0x40 || length > MaxDllSize) return false;
        byte[] bytes = new byte[length];
        for (int done = 0; done < bytes.Length;)
        {
            int n = RandomAccess.Read(handle, bytes.AsSpan(done), done);
            if (n == 0) return false;
            done += n;
        }
        if (bytes[0] != 'M' || bytes[1] != 'Z') return false;
        int pe = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(0x3C));
        if (pe < 0 || pe > bytes.Length - 4 || !bytes.AsSpan(pe, 4).SequenceEqual("PE\0\0"u8)) return false;
        return bytes.AsSpan().IndexOf(ProxyMarker) >= 0 && bytes.AsSpan().IndexOf(LogNameMarker) >= 0;
    }

    static Result RefuseForeign(string dll)
    {
        LogSink($"install: {dll} is not the Lazy SF2 Patch's winmm.dll; it was left alone and the patch was NOT installed");
        return Result.Foreign;
    }

    public static State GetState(string? gameDir) => GetState(gameDir, PayloadDll, PayloadExporterDll, PayloadNetDll, PayloadLobbyCat);

    internal static State GetState(string? gameDir, string payloadDll, string payloadExporter, string? payloadNet = null, string? payloadCat = null)
    {
        if (gameDir == null) return State.GameNotFound;
        string dll = Path.Combine(gameDir, DllName);
        bool ours = File.Exists(Path.Combine(gameDir, ManifestName));
        if (!File.Exists(dll)) return State.NotInstalled;
        // Without the manifest even an identical DLL is Outdated, so that the next install writes one.
        if (!ours) return IsOurDll(dll) ? State.Outdated : State.Foreign;
        bool current = SameContent(dll, payloadDll) && SameContent(Path.Combine(gameDir, ExporterRelPath), payloadExporter)
            && (payloadNet == null || SameContent(Path.Combine(gameDir, NetDllRelPath), payloadNet))
            && (payloadNet == null || (payloadCat != null && SameContent(Path.Combine(gameDir, LobbyCatRelPath), payloadCat)));
        return current ? State.Installed : State.Outdated;
    }

    public static Result Install(string? gameDir) => Install(gameDir, PayloadDll, PayloadExporterDll, PayloadNetDll, PayloadLobbyCat);

    // The payload path is a parameter so tests can run Install without the shipped payload folder.
    // With a netcode DLL the lobby archive belongs to the payload: without it nothing is changed.
    internal static Result Install(string? gameDir, string payloadDll, string payloadExporter, string? payloadNet = null, string? payloadCat = null)
    {
        if (gameDir == null) return Result.GameNotFound;
        if (payloadNet != null && (payloadCat == null || !File.Exists(payloadCat)))
        {
            LogSink($"install: the payload has no {Path.GetFileName(LobbyCatRelPath)}; nothing was changed");
            return Result.Failed;
        }
        if (HasReparsePoint(gameDir)) return Result.Failed;
        try
        {
            string dll = Path.Combine(gameDir, DllName);
            bool adopt = File.Exists(dll) && !File.Exists(Path.Combine(gameDir, ManifestName));
            if (adopt && !IsOurDll(dll)) return RefuseForeign(dll);
            // The real folder, resolved before any write; every later write is checked against it.
            BeforeResolve?.Invoke(gameDir);
            string? realGame = Native.FinalDirectoryPath(gameDir);
            if (realGame == null) return Result.Failed;
            // A folder swapped for a link since the check above would otherwise become the expected one.
            // This also refuses a subst or mapped-drive spelling of the folder.
            string wanted = TrimSeparators(Path.GetFullPath(gameDir));
            if (!TrimSeparators(realGame).Equals(wanted, StringComparison.OrdinalIgnoreCase))
            {
                LogSink($"install: final path {realGame} differs from {wanted}");
                return Result.Failed;
            }
            string manifest = Path.Combine(gameDir, ManifestName);
            byte[] payload = File.ReadAllBytes(payloadDll);
            byte[] exporter = File.ReadAllBytes(payloadExporter);
            byte[] manifestBytes = new UTF8Encoding(false).GetBytes(string.Join(Environment.NewLine, ManagedFiles) + Environment.NewLine);
            // A hand copy is checked again through the handle that will delete it, taken before the manifest claims the name
            // and held with no write or delete sharing: what is deleted is what was checked.
            using SafeFileHandle? verified = adopt ? Native.OpenForReplace(dll) : null;
            if (adopt && (verified == null || !IsOurDll(verified))) return RefuseForeign(dll);
            // Never write through an existing name: a link swapped in after the check is deleted
            // (not followed), and CreateNew refuses to open anything that exists.
            // Manifest first: if the DLL step then fails, the manifest already lists winmm.dll, so a later
            // uninstall or retry still works. The other order could leave our DLL with no manifest ("Foreign").
            if (!ReplaceFile(manifest, manifestBytes, gameDir, realGame) || !ReplaceFile(dll, payload, gameDir, realGame, verified)) return Result.Failed;
            if (adopt) LogSink("install: winmm.dll without a manifest is an earlier Lazy SF2 Patch, replaced");
            // Core is the game's own folder; a missing one is made, a reparse point was refused above.
            string core = Path.Combine(gameDir, "Core");
            Directory.CreateDirectory(core);
            if (HasReparsePoint(gameDir)) return Result.Failed;
            BeforeCoreWrite?.Invoke(core);
            if (!ReplaceFile(Path.Combine(gameDir, ExporterRelPath), exporter, core, Path.Combine(realGame, "Core"))) return Result.Failed;
            if (payloadNet != null && !ReplaceFile(Path.Combine(gameDir, NetDllRelPath), File.ReadAllBytes(payloadNet), core, Path.Combine(realGame, "Core"))) return Result.Failed;
            if (payloadCat != null)
            {
                string menu = Path.Combine(gameDir, "Menu");
                Directory.CreateDirectory(menu);
                if (HasReparsePoint(gameDir)) return Result.Failed;
                if (!ReplaceFile(Path.Combine(gameDir, LobbyCatRelPath), File.ReadAllBytes(payloadCat), menu, Path.Combine(realGame, "Menu"))) return Result.Failed;
            }
            if (payloadNet != null) SetNetworkKey(gameDir, realGame, LogSink);
            return Result.Ok;
        }
        catch (UnauthorizedAccessException) { return Result.AccessDenied; }
        catch (IOException) { return Result.Failed; }  // e.g. someone recreated the name, or the game holds the file
    }

    /// <summary>Test seam: runs just before the Core file is written, to simulate a swap after the check.</summary>
    internal static Action<string>? BeforeCoreWrite;

    /// <summary>Test seam: runs before the game folder's real path is resolved.</summary>
    internal static Action<string>? BeforeResolve;

    /// <summary>Where the installer logs refusals; the helper sets it to its log file.</summary>
    internal static Action<string> LogSink = _ => { };

    /// <summary>
    /// Deletes <paramref name="path"/> if present, then creates it fresh with the given bytes. Both steps
    /// work through handles and compare the handle's real parent folder with the real
    /// <paramref name="expected"/> (resolved once, early), so a link swapped in after the earlier checks cannot send the delete or the
    /// write elsewhere. False if the delete was denied although the folder itself is writable (how a
    /// winmm.dll the running game has loaded fails), or if a path check fails. <paramref name="opened"/> is an
    /// already checked delete handle for <paramref name="path"/>; it is closed here.
    /// </summary>
    static bool ReplaceFile(string path, byte[] content, string dir, string expected, SafeFileHandle? opened = null)
    {
        try
        {
            using (var old = opened ?? Native.OpenForDelete(path))
            {
                if (old != null)
                {
                    if (!InDir(Native.FinalPath(old), expected)) return false;
                    if (!Native.SetDeleteOnClose(old, true)) return false;
                }
            }  // closed here: the delete happens now, before the new file is created
        }
        catch (UnauthorizedAccessException) when (FolderIsWritable(dir)) { return false; }
        using var handle = Native.CreateNewFile(path);
        if (!InDir(Native.FinalPath(handle), expected))
        {
            Native.SetDeleteOnClose(handle, true);  // it landed somewhere else: remove it through the same handle
            return false;
        }
        using var fs = new FileStream(handle, FileAccess.Write);
        fs.Write(content);
        return true;
    }

    static bool InDir(string? finalPath, string expectedDir)
    {
        string? parent = finalPath == null ? null : Path.GetDirectoryName(finalPath);
        return parent != null && TrimSeparators(parent).Equals(TrimSeparators(expectedDir), StringComparison.OrdinalIgnoreCase);
    }

    // Folder-level write access, probed by creating and deleting a uniquely named file.
    static bool FolderIsWritable(string dir)
    {
        string probe = Path.Combine(dir, ".lazysf2-" + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            using (new FileStream(probe, FileMode.CreateNew, FileAccess.Write, FileShare.None)) { }
            File.Delete(probe);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    /// <summary>
    /// Files to remove: manifest lines that, trimmed, equal one of the managed names (allow-list,
    /// case-insensitive). Anything else, such as "C:x" or "sub\winmm.dll", is ignored, because this
    /// runs elevated and the folder is often writable by non-admins.
    /// </summary>
    public static IReadOnlyList<string> InstalledFiles(string gameDir)
    {
        string manifest = Path.Combine(gameDir, ManifestName);
        if (!File.Exists(manifest)) return [];
        string root = TrimSeparators(Path.GetFullPath(gameDir));
        var result = new List<string>();
        foreach (string line in File.ReadAllLines(manifest))
        {
            string name = line.Trim();
            string? managed = ManagedFiles.FirstOrDefault(m => m.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (managed == null) continue;
            string path = Path.GetFullPath(Path.Combine(gameDir, managed));
            string? parent = Path.GetDirectoryName(path);
            string? sub = Path.GetDirectoryName(managed);
            string expectedParent = string.IsNullOrEmpty(sub) ? root : Path.Combine(root, sub);
            if (parent == null || !TrimSeparators(parent).Equals(expectedParent, StringComparison.OrdinalIgnoreCase)) continue;
            if (File.Exists(path) && !result.Contains(path, StringComparer.OrdinalIgnoreCase)) result.Add(path);
        }
        return result;
    }

    static string TrimSeparators(string p) => p.Length > 3 ? p.TrimEnd('\\', '/') : p;

    /// <summary>
    /// True if the game folder or any parent directory is a reparse point (junction, symlink), or an
    /// existing managed file in it is one. A drive root is never counted.
    /// </summary>
    public static bool HasReparsePoint(string gameDir)
    {
        try
        {
            string full = TrimSeparators(Path.GetFullPath(gameDir));
            string root = TrimSeparators(Path.GetPathRoot(full) ?? "");
            for (string? d = full; d != null; d = Path.GetDirectoryName(d))
            {
                if (TrimSeparators(d).Equals(root, StringComparison.OrdinalIgnoreCase)) break;
                if (Directory.Exists(d) && new DirectoryInfo(d).Attributes.HasFlag(FileAttributes.ReparsePoint)) return true;
            }
            foreach (string sub in new[] { "Core", "Menu" })
            {
                var d = new DirectoryInfo(Path.Combine(full, sub));
                if (d.Exists && d.Attributes.HasFlag(FileAttributes.ReparsePoint)) return true;
            }
            foreach (string name in ManagedFiles)
            {
                var fi = new FileInfo(Path.Combine(full, name));
                if (fi.Exists && fi.Attributes.HasFlag(FileAttributes.ReparsePoint)) return true;
            }
            return false;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return true;  // can't tell: refuse
        }
    }

    /// <summary>Removes the manifest's files. Does not touch Options.ini; see the overload.</summary>
    public static Result Uninstall(string? gameDir) => Uninstall(gameDir, null, null);

    /// <summary>
    /// Removes the manifest's files and, when <paramref name="optionsIni"/> is given, clears the game's
    /// ExporterDLL key if it names our DLL. A key problem is logged and never changes the result.
    /// </summary>
    public static Result Uninstall(string? gameDir, string? optionsIni, Action<string>? log)
    {
        if (gameDir == null) return Result.GameNotFound;
        if (HasReparsePoint(gameDir)) return Result.Failed;
        Result result;
        try
        {
            // The manifest goes last, so a partial removal can be retried.
            foreach (string f in InstalledFiles(gameDir).OrderBy(f => f.EndsWith(ManifestName)))
                File.Delete(f);
            result = Result.Ok;
        }
        catch (UnauthorizedAccessException) { result = Result.AccessDenied; }
        catch (IOException) { result = Result.Failed; }
        // Also when a file is left (an elevated delete may follow): the key must not name a missing DLL.
        if (optionsIni != null) ClearExporterKey(optionsIni, log ?? (_ => { }));
        ClearNetworkKey(gameDir, log ?? LogSink);
        return result;
    }

    public enum EditResult { Written, Unchanged, Refused, Failed }

    /// <summary>Test seam: runs after each step of an in-place write ("extend", "write", "flush", "truncate"); a throw simulates a failure there.</summary>
    internal static Action<string>? InPlaceStep;

    /// <summary>
    /// Edits an existing file in place through one handle and never deletes it, so its ACL, attributes and
    /// creation time stay. The handle is opened without following a link at the file's own name and with no
    /// write sharing; its real parent folder must be <paramref name="expectedDir"/>. The bytes are read through the
    /// same handle and given to <paramref name="transform"/> (null = nothing to write). A file that grows gets its new length
    /// first, so a full disk fails before any byte changes. After a failed write the old bytes are written back.
    /// </summary>
    internal static EditResult EditInPlace(string path, string expectedDir, Func<byte[], byte[]?> transform, Action<string> log)
    {
        using var handle = Native.OpenForEdit(path);
        if (handle == null) { log($"edit: {Path.GetFileName(path)} not found"); return EditResult.Failed; }
        if (Native.IsReparsePoint(handle)) { log($"edit: {Path.GetFileName(path)} is a link, refused"); return EditResult.Refused; }
        if (!InDir(Native.FinalPath(handle), expectedDir)) { log($"edit: {Path.GetFileName(path)} is not in the expected folder, refused"); return EditResult.Refused; }
        using var fs = new FileStream(handle, FileAccess.ReadWrite, 1);
        byte[] old = new byte[fs.Length];
        fs.ReadExactly(old);
        byte[]? output = transform(old);
        if (output == null) return EditResult.Unchanged;
        try
        {
            if (output.Length > old.Length) { fs.SetLength(output.Length); InPlaceStep?.Invoke("extend"); }
            fs.Position = 0;
            fs.Write(output);
            InPlaceStep?.Invoke("write");
            fs.Flush(true);
            InPlaceStep?.Invoke("flush");
            if (output.Length < old.Length) { fs.SetLength(output.Length); fs.Flush(true); InPlaceStep?.Invoke("truncate"); }
            return EditResult.Written;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            try
            {
                fs.SetLength(Math.Max(old.Length, output.Length));
                fs.Position = 0;
                fs.Write(old);
                fs.SetLength(old.Length);
                fs.Flush(true);
                log($"edit: writing {Path.GetFileName(path)} failed ({e.Message}); the old content was written back");
            }
            catch (Exception e2) when (e2 is IOException or UnauthorizedAccessException)
            {
                log($"edit: writing {Path.GetFileName(path)} failed ({e.Message}) and so did writing the old content back ({e2.Message})");
            }
            return EditResult.Failed;
        }
    }

    /// <summary>
    /// Sets <c>[System] NetworkLayerDLL</c> in the game folder's StrikeFighters2.ini to our DLL when it is empty
    /// or missing. A key naming another DLL is left alone and logged as "multiplayer off". The file is edited in
    /// place (see <see cref="EditInPlace"/>). Never throws.
    /// </summary>
    static void SetNetworkKey(string gameDir, string realGame, Action<string> log)
    {
        string ini = Path.Combine(gameDir, GameIniName);
        try
        {
            if (!File.Exists(ini)) { log($"network key: {GameIniName} not found, multiplayer off"); return; }
            string? note = null;
            var r = EditInPlace(ini, realGame, bytes =>
            {
                switch (GameIni.SetKey(bytes, "System", "NetworkLayerDLL", NetDllName, NetKeyIsOurs, out byte[] output))
                {
                    case GameIni.Outcome.Foreign: note = "network key: [System] NetworkLayerDLL names another DLL, left alone; multiplayer off"; return null;
                    case GameIni.Outcome.AlreadySet: note = "network key: [System] NetworkLayerDLL already names our DLL"; return null;
                }
                return output;
            }, log);
            if (note != null) log(note);
            else if (r == EditResult.Written) log("network key: set [System] NetworkLayerDLL");
            else if (r != EditResult.Unchanged) log($"network key: could not write {GameIniName}, multiplayer off");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            log($"network key: could not set NetworkLayerDLL: {e.GetType().Name}: {e.Message}; multiplayer off");
        }
    }

    /// <summary>Empties <c>[System] NetworkLayerDLL</c> when it still names our DLL. Never throws.</summary>
    static void ClearNetworkKey(string gameDir, Action<string> log)
    {
        string ini = Path.Combine(gameDir, GameIniName);
        try
        {
            if (!File.Exists(ini)) return;
            string? realGame = Native.FinalDirectoryPath(gameDir);
            if (realGame == null) { log("network key: game folder path not resolved, left alone"); return; }
            bool notOurs = false;
            var r = EditInPlace(ini, realGame, bytes =>
            {
                if (GameIni.ClearKey(bytes, "System", "NetworkLayerDLL", NetKeyIsOurs, out byte[] output) != GameIni.Outcome.Cleared) { notOurs = true; return null; }
                return output;
            }, log);
            if (notOurs) log("network key: NetworkLayerDLL does not name our DLL, left as is");
            else if (r == EditResult.Written) log("network key: cleared [System] NetworkLayerDLL");
            else if (r != EditResult.Unchanged) log($"network key: could not write {GameIniName}");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            log($"network key: could not clear NetworkLayerDLL: {e.GetType().Name}: {e.Message}");
        }
    }

    /// <summary>True if the NetworkLayerDLL value names our DLL: same rule as the exporter key.</summary>
    public static bool NetKeyIsOurs(string value)
    {
        value = value.Trim(' ');
        int slash = value.LastIndexOfAny(['\\', '/']);
        if (slash >= 0) value = value[(slash + 1)..];
        return value.Equals(NetDllName, StringComparison.OrdinalIgnoreCase)
            || value.Equals(NetDllName + ".dll", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>
    /// Empties <c>[MotionExporter] ExporterDLL</c> in the given Options.ini when it names our DLL. Keeps the
    /// file's encoding, BOM and line endings and changes only that line. Never throws.
    /// </summary>
    public static KeyResult ClearExporterKey(string iniPath, Action<string> log)
    {
        try
        {
            var fi = new FileInfo(iniPath);
            if (!fi.Exists) { log($"exporter key: {iniPath} not found, nothing to clear"); return KeyResult.NotFound; }
            if (fi.Attributes.HasFlag(FileAttributes.ReparsePoint)) { log("exporter key: Options.ini is a link, left alone"); return KeyResult.Failed; }
            byte[] bytes = File.ReadAllBytes(iniPath);
            int bom = 0;
            Encoding enc;
            if (bytes.Length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) { enc = new UnicodeEncoding(false, false); bom = 2; }
            else if (bytes.Length >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) { enc = new UnicodeEncoding(true, false); bom = 2; }
            else if (bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) { enc = new UTF8Encoding(false); bom = 3; }
            else enc = Encoding.Latin1;
            string text = enc.GetString(bytes, bom, bytes.Length - bom);
            string[] lines = Regex.Split(text, @"(?<=\n)");
            bool section = false, changed = false;
            for (int i = 0; i < lines.Length; i++)
            {
                Match head = Regex.Match(lines[i], @"^\s*\[([^\]]*)\]");
                if (head.Success) { section = head.Groups[1].Value.Trim().Equals("MotionExporter", StringComparison.OrdinalIgnoreCase); continue; }
                Match kv = section ? Regex.Match(lines[i], @"^(\s*ExporterDLL\s*=)(.*?)(\r?\n?)$") : Match.Empty;
                if (kv.Success && ExporterKeyIsOurs(kv.Groups[2].Value))
                {
                    lines[i] = kv.Groups[1].Value + kv.Groups[3].Value;
                    changed = true;
                }
            }
            if (!changed) { log("exporter key: ExporterDLL does not name our DLL, left as is"); return KeyResult.NotOurs; }
            byte[] body = enc.GetBytes(string.Concat(lines));
            byte[] output = new byte[bom + body.Length];
            Array.Copy(bytes, output, bom);
            body.CopyTo(output, bom);
            File.WriteAllBytes(iniPath, output);
            log("exporter key: cleared [MotionExporter] ExporterDLL");
            return KeyResult.Cleared;
        }
        catch (Exception e)
        {
            log($"exporter key: could not clear ExporterDLL: {e.GetType().Name}: {e.Message}");
            return KeyResult.Failed;
        }
    }

    /// <summary>
    /// True if the ExporterDLL value names our exporter: trimmed, ASCII case-insensitive, the bare name,
    /// with .dll, or a path (after the last backslash or slash) to either. Port of src/exporter_key.h.
    /// </summary>
    public static bool ExporterKeyIsOurs(string value)
    {
        value = value.Trim(' ');
        int slash = value.LastIndexOfAny(['\\', '/']);
        if (slash >= 0) value = value[(slash + 1)..];
        return value.Equals(ExporterName, StringComparison.OrdinalIgnoreCase)
            || value.Equals(ExporterName + ".dll", StringComparison.OrdinalIgnoreCase);
    }

    static bool SameContent(string a, string b)
    {
        if (!File.Exists(a) || !File.Exists(b)) return false;
        using var sha = SHA256.Create();
        using var fa = File.OpenRead(a);
        using var fb = File.OpenRead(b);
        return sha.ComputeHash(fa).AsSpan().SequenceEqual(SHA256.HashData(fb));
    }
}
