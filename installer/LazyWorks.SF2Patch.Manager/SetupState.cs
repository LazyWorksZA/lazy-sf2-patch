using System.Security.AccessControl;
using System.Security.Principal;

namespace LazyWorks.SF2Patch.Manager;

/// <summary>
/// Where the helper keeps its log and the pending-install marker: folders Velopack never touches (its own
/// install root is managed and cleaned around the hooks, so files there did not survive).
/// The log goes to a locked-down %ProgramData%\LazySF2Patch when elevated, else to the user's
/// %LOCALAPPDATA%\LazySF2Patch. The marker is per user, always in %LOCALAPPDATA%: nothing acts on its content.
/// </summary>
static class SetupState
{
    internal const string FolderName = "LazySF2Patch";
    internal const long MaxLogBytes = 1024 * 1024;

    static readonly SecurityIdentifier SystemSid = new(WellKnownSidType.LocalSystemSid, null);
    static readonly SecurityIdentifier AdminsSid = new(WellKnownSidType.BuiltinAdministratorsSid, null);
    static readonly SecurityIdentifier UsersSid = new(WellKnownSidType.BuiltinUsersSid, null);

    const FileSystemRights WriteRights = FileSystemRights.WriteData | FileSystemRights.AppendData | FileSystemRights.WriteExtendedAttributes
        | FileSystemRights.WriteAttributes | FileSystemRights.DeleteSubdirectoriesAndFiles | FileSystemRights.Delete
        | FileSystemRights.ChangePermissions | FileSystemRights.TakeOwnership;

    internal static bool IsElevated()
    {
        using var id = WindowsIdentity.GetCurrent();
        return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
    }

    /// <summary>The per-user folder (log fallback, and the marker). Created if needed; null if that fails or it is a reparse point.</summary>
    internal static string? UserDir(string? localAppData)
    {
        if (string.IsNullOrEmpty(localAppData)) return null;
        string dir = Path.Combine(localAppData, FolderName);
        try { Directory.CreateDirectory(dir); return IsReparse(dir) ? null : dir; }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    /// <summary>
    /// The log folder. Elevated: %ProgramData%\LazySF2Patch if it is created or validated as admin-only, else
    /// null (no log; the reason is in <paramref name="note"/>, memory only): an elevated process never uses a per-user folder.
    /// Not elevated: the per-user folder.
    /// </summary>
    internal static string? ChooseDir(string? programData, string? localAppData, bool elevated, out string? note)
    {
        note = null;
        if (!elevated) return UserDir(localAppData);
        if (string.IsNullOrEmpty(programData)) { note = "no ProgramData folder"; return null; }
        string dir = Path.Combine(programData, FolderName);
        string? why = PrepareProtectedDir(dir);
        if (why == null) return dir;
        note = $"state folder {dir} not used: {why}";
        return null;
    }

    /// <summary>Null when the file is absent or a regular file owned by SYSTEM or Administrators, else the reason.</summary>
    internal static string? CheckLogFile(string path)
    {
        try
        {
            if (!File.Exists(path) && !IsReparse(path)) return null;
            if (IsReparse(path)) return $"{Path.GetFileName(path)} is a reparse point";
            var owner = new FileInfo(path).GetAccessControl().GetOwner(typeof(SecurityIdentifier)) as SecurityIdentifier;
            if (owner == null || (!owner.Equals(SystemSid) && !owner.Equals(AdminsSid))) return $"{Path.GetFileName(path)} is owned by {owner?.Value ?? "unknown"}";
            return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidOperationException) { return e.Message; }
    }

    /// <summary>Null when the folder is now admin-only, else the reason it is refused. Does no file I/O in a refused folder.</summary>
    static string? PrepareProtectedDir(string dir)
    {
        try
        {
            var info = new DirectoryInfo(dir);
            if (info.Exists)
            {
                if (IsReparse(dir)) return "it is a reparse point";
                var owner = info.GetAccessControl().GetOwner(typeof(SecurityIdentifier)) as SecurityIdentifier;
                if (owner == null || (!owner.Equals(SystemSid) && !owner.Equals(AdminsSid))) return $"owner is {owner?.Value ?? "unknown"}";
                info.SetAccessControl(ProtectedSecurity());
            }
            else
            {
                info.Create(ProtectedSecurity());
            }
            if (IsReparse(dir)) return "it is a reparse point";
            if (HasNonAdminWrite(new DirectoryInfo(dir).GetAccessControl())) return "a non-admin can write to it";
            return CheckLogFile(Path.Combine(dir, "lazysf2-setup.log")) ?? CheckLogFile(Path.Combine(dir, "lazysf2-setup.log.1"));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidOperationException) { return e.Message; }
    }

    /// <summary>SYSTEM and Administrators full control, Users read and execute, no inheritance from the parent.</summary>
    internal static DirectorySecurity ProtectedSecurity()
    {
        var sec = new DirectorySecurity();
        sec.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
        var inherit = InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit;
        sec.AddAccessRule(new FileSystemAccessRule(SystemSid, FileSystemRights.FullControl, inherit, PropagationFlags.None, AccessControlType.Allow));
        sec.AddAccessRule(new FileSystemAccessRule(AdminsSid, FileSystemRights.FullControl, inherit, PropagationFlags.None, AccessControlType.Allow));
        sec.AddAccessRule(new FileSystemAccessRule(UsersSid, FileSystemRights.ReadAndExecute, inherit, PropagationFlags.None, AccessControlType.Allow));
        sec.SetOwner(AdminsSid);
        return sec;
    }

    /// <summary>True when an allow rule gives any SID other than SYSTEM and Administrators a write-type right.</summary>
    internal static bool HasNonAdminWrite(FileSystemSecurity sec)
    {
        foreach (FileSystemAccessRule r in sec.GetAccessRules(true, true, typeof(SecurityIdentifier)))
        {
            if (r.AccessControlType != AccessControlType.Allow) continue;
            var sid = (SecurityIdentifier)r.IdentityReference;
            if (sid.Equals(SystemSid) || sid.Equals(AdminsSid)) continue;
            if ((r.FileSystemRights & WriteRights) != 0) return true;
        }
        return false;
    }

    internal static bool IsReparse(string path)
    {
        try { return File.GetAttributes(path).HasFlag(FileAttributes.ReparsePoint); }
        catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException) { return false; }
    }

    /// <summary>Moves a log over the cap to <c>.1</c> (replacing an older one). Refuses reparse points.</summary>
    internal static void Rotate(string path, long maxBytes = MaxLogBytes)
    {
        try
        {
            if (!File.Exists(path) || IsReparse(path) || IsReparse(path + ".1") || new FileInfo(path).Length <= maxBytes) return;
            File.Move(path, path + ".1", overwrite: true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>Appends one line, rotating first. Never throws; does nothing when the log or its <c>.1</c> is a reparse point.</summary>
    internal static void Append(string path, string line)
    {
        try
        {
            if (IsReparse(path) || IsReparse(path + ".1")) return;
            Rotate(path);
            using var fs = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.Read);
            if (IsReparse(path)) return;  // swapped for a link between the check and the open
            var bytes = System.Text.Encoding.UTF8.GetBytes(line + Environment.NewLine);
            fs.Write(bytes, 0, bytes.Length);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>Writes the marker exclusively. Throws IOException for a reparse point.</summary>
    internal static void WriteMarker(string path, string? text)
    {
        if (IsReparse(path)) throw new IOException("the marker is a reparse point");
        using var fs = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
        using var w = new StreamWriter(fs);
        w.Write(text);
    }

    /// <summary>Deletes the marker. Throws IOException for a reparse point.</summary>
    internal static void DeleteMarker(string path)
    {
        if (IsReparse(path)) throw new IOException("the marker is a reparse point");
        File.Delete(path);
    }
}
