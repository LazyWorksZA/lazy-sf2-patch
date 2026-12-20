using System.Text;
using Xunit;

namespace LazyWorks.SF2Patch.Manager.Tests;

public sealed class GameIniTests
{
    static byte[] Utf16(string s, bool bom = true) =>
        (bom ? Encoding.Unicode.GetPreamble() : []).Concat(Encoding.Unicode.GetBytes(s)).ToArray();

    static string Text(byte[] b) => Encoding.Unicode.GetString(b).TrimStart('\uFEFF');

    const string Stock = "[System]\r\nMessageSystemDLL=Msg\r\nNetworkLayerDLL=\r\nFaderDLL=Fader\r\n[Other]\r\nNetworkLayerDLL=keep\r\n";

    [Fact]
    public void Set_fills_an_empty_key_and_keeps_every_other_byte()
    {
        byte[] input = Utf16(Stock);
        var o = GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.Set, o);
        Assert.Equal(Stock.Replace("[System]\r\nMessageSystemDLL=Msg\r\nNetworkLayerDLL=", "[System]\r\nMessageSystemDLL=Msg\r\nNetworkLayerDLL=LazySF2PatchNet"), Text(output));
        Assert.Equal(new byte[] { 0xFF, 0xFE }, output[..2]);
    }

    [Fact]
    public void Set_then_clear_gives_back_the_original_bytes()
    {
        byte[] input = Utf16(Stock);
        GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] set);
        var o = GameIni.ClearKey(set, "System", "NetworkLayerDLL", ModInstaller.NetKeyIsOurs, out byte[] cleared);
        Assert.Equal(GameIni.Outcome.Cleared, o);
        Assert.Equal(input, cleared);
    }

    [Fact]
    public void Set_keeps_a_key_that_names_another_dll()
    {
        byte[] input = Utf16(Stock.Replace("NetworkLayerDLL=\r\nFader", "NetworkLayerDLL=OtherNet\r\nFader"));
        var o = GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.Foreign, o);
        Assert.Equal(input, output);
    }

    [Fact]
    public void Set_when_already_ours_changes_nothing()
    {
        byte[] input = Utf16(Stock.Replace("NetworkLayerDLL=\r\nFader", "NetworkLayerDLL=lazysf2patchnet.dll\r\nFader"));
        var o = GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.AlreadySet, o);
        Assert.Equal(input, output);
    }

    [Fact]
    public void Clear_leaves_a_foreign_key_alone()
    {
        byte[] input = Utf16(Stock.Replace("NetworkLayerDLL=\r\nFader", "NetworkLayerDLL=OtherNet\r\nFader"));
        var o = GameIni.ClearKey(input, "System", "NetworkLayerDLL", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.NotOurs, o);
        Assert.Equal(input, output);
    }

    [Fact]
    public void Clear_only_touches_the_named_section()
    {
        byte[] input = Utf16("[Other]\r\nNetworkLayerDLL=LazySF2PatchNet\r\n[System]\r\nFoo=1\r\n");
        var o = GameIni.ClearKey(input, "System", "NetworkLayerDLL", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.NotOurs, o);
        Assert.Equal(input, output);
    }

    [Fact]
    public void Set_adds_a_missing_key_to_the_section()
    {
        byte[] input = Utf16("[System]\r\nFaderDLL=Fader\r\n[Other]\r\nA=1\r\n");
        var o = GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.Set, o);
        Assert.Equal("[System]\r\nNetworkLayerDLL=LazySF2PatchNet\r\nFaderDLL=Fader\r\n[Other]\r\nA=1\r\n", Text(output));
    }

    [Fact]
    public void Set_adds_a_missing_section_at_the_end_even_without_a_final_newline()
    {
        byte[] input = Utf16("[Other]\r\nA=1");
        var o = GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(GameIni.Outcome.Set, o);
        Assert.Equal("[Other]\r\nA=1\r\n[System]\r\nNetworkLayerDLL=LazySF2PatchNet\r\n", Text(output));
    }

    [Fact]
    public void Lf_line_endings_and_utf8_files_keep_their_form()
    {
        byte[] input = new UTF8Encoding(true).GetPreamble().Concat(Encoding.UTF8.GetBytes("[System]\nNetworkLayerDLL=\nX=\u00e9\n")).ToArray();
        GameIni.SetKey(input, "System", "NetworkLayerDLL", "LazySF2PatchNet", ModInstaller.NetKeyIsOurs, out byte[] output);
        Assert.Equal(new UTF8Encoding(true).GetPreamble().Concat(Encoding.UTF8.GetBytes("[System]\nNetworkLayerDLL=LazySF2PatchNet\nX=\u00e9\n")).ToArray(), output);
    }

    [Theory]
    [InlineData("LazySF2PatchNet", true)]
    [InlineData("lazysf2patchnet.DLL", true)]
    [InlineData(@"Core\LazySF2PatchNet.dll", true)]
    [InlineData("LazySF2PatchNetX", false)]
    [InlineData("", false)]
    public void NetKeyIsOurs_rule(string value, bool expected) => Assert.Equal(expected, ModInstaller.NetKeyIsOurs(value));
}
