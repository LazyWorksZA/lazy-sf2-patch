using System.Security.AccessControl;
using System.Security.Principal;
using LazyWorks.SF2Patch.Manager;
using Xunit;

namespace LazyWorks.SF2Patch.Manager.Tests;

public sealed class SetupStateTests : IDisposable
{
    readonly string root = Path.Combine(Path.GetTempPath(), "lsf2-state-" + Guid.NewGuid().ToString("N"));
    public SetupStateTests() => Directory.CreateDirectory(root);
    public void Dispose() { try { Directory.Delete(root, true); } catch (IOException) { } }

    [Fact]
    public void NotElevatedUsesLocalAppDataOnly()
    {
        string pd = Path.Combine(root, "pd"), la = Path.Combine(root, "la");
        Assert.Equal(Path.Combine(la, "LazySF2Patch"), SetupState.ChooseDir(pd, la, elevated: false, out var note));
        Assert.Null(note);
        Assert.False(Directory.Exists(pd));
    }

    [Fact]
    public void ElevatedFallsBackWhenProgramDataIsRefused()
    {
        string blocker = Path.Combine(root, "file");  // a file where a folder is needed
        File.WriteAllText(blocker, "x");
        string la = Path.Combine(root, "la");
        Assert.Equal(Path.Combine(la, "LazySF2Patch"), SetupState.ChooseDir(blocker, la, elevated: true, out var note));
        Assert.NotNull(note);
    }

    [Fact]
    public void ExistingFolderOwnedByAUserIsRefused()
    {
        string pd = Path.Combine(root, "pd");
        Directory.CreateDirectory(Path.Combine(pd, "LazySF2Patch"));  // owned by the test user, not an admin group (or the folder is permissive)
        string la = Path.Combine(root, "la");
        string? dir = SetupState.ChooseDir(pd, la, elevated: true, out var note);
        if (SetupState.IsElevated()) return;  // an elevated run owns it as Administrators
        Assert.Equal(Path.Combine(la, "LazySF2Patch"), dir);
        Assert.NotNull(note);
    }

    [Fact]
    public void AclWithAUserWriteRightIsRejected()
    {
        var users = new SecurityIdentifier(WellKnownSidType.BuiltinUsersSid, null);
        var sec = SetupState.ProtectedSecurity();
        Assert.False(SetupState.HasNonAdminWrite(sec));
        sec.AddAccessRule(new FileSystemAccessRule(users, FileSystemRights.CreateFiles | FileSystemRights.AppendData, AccessControlType.Allow));
        Assert.True(SetupState.HasNonAdminWrite(sec));
    }

    [Fact]
    public void ModifyForAuthenticatedUsersIsRejected()
    {
        var sec = new DirectorySecurity();
        sec.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier(WellKnownSidType.AuthenticatedUserSid, null), FileSystemRights.Modify, AccessControlType.Allow));
        Assert.True(SetupState.HasNonAdminWrite(sec));
    }

    [Fact]
    public void ReadOnlyUsersAreAccepted()
    {
        var sec = new DirectorySecurity();
        sec.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier(WellKnownSidType.BuiltinUsersSid, null), FileSystemRights.ReadAndExecute, AccessControlType.Allow));
        Assert.False(SetupState.HasNonAdminWrite(sec));
    }

    [Fact]
    public void RotatesOverTheCap()
    {
        string log = Path.Combine(root, "a.log");
        File.WriteAllText(log, new string('x', 50));
        SetupState.Rotate(log, 40);
        Assert.False(File.Exists(log));
        Assert.True(File.Exists(log + ".1"));
        SetupState.Append(log, "new");
        Assert.Equal("new" + Environment.NewLine, File.ReadAllText(log));
    }

    [Fact]
    public void KeepsASmallLog()
    {
        string log = Path.Combine(root, "b.log");
        SetupState.Append(log, "one");
        SetupState.Append(log, "two");
        Assert.Equal($"one{Environment.NewLine}two{Environment.NewLine}", File.ReadAllText(log));
        Assert.False(File.Exists(log + ".1"));
    }

    /// <summary>Makes a symbolic link, or returns false when the account may not (needs developer mode or admin).</summary>
    bool TryLink(string link, string target)
    {
        try { File.CreateSymbolicLink(link, target); return true; }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    [Fact]
    public void ReparsePointLogAndMarkerAreRefused()
    {
        string target = Path.Combine(root, "target.txt");
        File.WriteAllText(target, "keep");
        string log = Path.Combine(root, "c.log"), marker = Path.Combine(root, "pending-install");
        if (!TryLink(log, target) || !TryLink(marker, target)) return;  // cannot make links here
        Assert.True(SetupState.IsReparse(log));
        SetupState.Append(log, "evil");
        Assert.Equal("keep", File.ReadAllText(target));
        Assert.Throws<IOException>(() => SetupState.WriteMarker(marker, "C:\\x"));
        Assert.Throws<IOException>(() => SetupState.DeleteMarker(marker));
        Assert.Equal("keep", File.ReadAllText(target));
    }

    [Fact]
    public void ReparsePointOldLogIsRefused()
    {
        string target = Path.Combine(root, "t2.txt");
        File.WriteAllText(target, "keep");
        string log = Path.Combine(root, "d.log");
        File.WriteAllText(log, new string('x', 50));
        if (!TryLink(log + ".1", target)) return;
        SetupState.Rotate(log, 40);
        Assert.True(File.Exists(log));  // not moved over the link
        Assert.Equal("keep", File.ReadAllText(target));
    }

    [Fact]
    public void MarkerIsWrittenAndHeldExclusively()
    {
        string marker = Path.Combine(root, "pending-install");
        SetupState.WriteMarker(marker, "C:\\Game");
        Assert.Equal("C:\\Game", File.ReadAllText(marker));
        SetupState.DeleteMarker(marker);
        Assert.False(File.Exists(marker));
    }
}
