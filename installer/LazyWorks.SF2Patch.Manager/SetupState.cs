namespace LazyWorks.SF2Patch.Manager;

/// <summary>
/// Where the helper keeps its log and the pending-install marker: a folder Velopack never touches
/// (its own install root is managed and cleaned around the hooks, so files there did not survive).
/// </summary>
static class SetupState
{
    internal const string FolderName = "LazySF2Patch";
    internal const long MaxLogBytes = 1024 * 1024;

    /// <summary>The first of %ProgramData% and %LOCALAPPDATA% (each plus the product folder) that can be created and written, or null.</summary>
    internal static string? ChooseDir(string? programData, string? localAppData)
    {
        foreach (string? root in new[] { programData, localAppData })
        {
            if (string.IsNullOrEmpty(root)) continue;
            string dir = Path.Combine(root, FolderName);
            if (Writable(dir)) return dir;
        }
        return null;
    }

    static bool Writable(string dir)
    {
        try
        {
            Directory.CreateDirectory(dir);
            string probe = Path.Combine(dir, $"write-test-{Environment.ProcessId}.tmp");
            File.WriteAllText(probe, "");
            File.Delete(probe);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    /// <summary>Moves a log over the cap to <c>.1</c> (replacing an older one), so it is never more than about twice the cap on disk.</summary>
    internal static void Rotate(string path, long maxBytes = MaxLogBytes)
    {
        try
        {
            if (!File.Exists(path) || new FileInfo(path).Length <= maxBytes) return;
            File.Move(path, path + ".1", overwrite: true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>Appends one line, rotating first. Never throws.</summary>
    internal static void Append(string path, string line)
    {
        try
        {
            Rotate(path);
            File.AppendAllText(path, line + Environment.NewLine);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }
}
