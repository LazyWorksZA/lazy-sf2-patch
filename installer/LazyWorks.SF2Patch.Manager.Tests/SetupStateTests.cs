using LazyWorks.SF2Patch.Manager;
using Xunit;

namespace LazyWorks.SF2Patch.Manager.Tests;

public sealed class SetupStateTests : IDisposable
{
    readonly string root = Path.Combine(Path.GetTempPath(), "lsf2-state-" + Guid.NewGuid().ToString("N"));
    public SetupStateTests() => Directory.CreateDirectory(root);
    public void Dispose() { try { Directory.Delete(root, true); } catch (IOException) { } }

    [Fact]
    public void PrefersProgramData()
    {
        string pd = Path.Combine(root, "pd"), la = Path.Combine(root, "la");
        Assert.Equal(Path.Combine(pd, "LazySF2Patch"), SetupState.ChooseDir(pd, la));
        Assert.False(Directory.Exists(la));
    }

    [Fact]
    public void FallsBackWhenProgramDataCannotBeWritten()
    {
        string blocker = Path.Combine(root, "file");  // a file where a folder is needed: CreateDirectory fails
        File.WriteAllText(blocker, "x");
        string la = Path.Combine(root, "la");
        Assert.Equal(Path.Combine(la, "LazySF2Patch"), SetupState.ChooseDir(blocker, la));
    }

    [Fact]
    public void FallsBackWhenProgramDataMissing() =>
        Assert.Equal(Path.Combine(root, "LazySF2Patch"), SetupState.ChooseDir(null, root));

    [Fact]
    public void NullWhenNothingWritable()
    {
        string blocker = Path.Combine(root, "file");
        File.WriteAllText(blocker, "x");
        Assert.Null(SetupState.ChooseDir(blocker, ""));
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
}
