using System.Text;
using System.Text.RegularExpressions;

namespace LazyWorks.SF2Patch.Manager;

/// <summary>
/// Sets or clears one key in a game ini, as bytes in and bytes out, so it needs no game folder. Keeps the
/// file's encoding, BOM and line endings and changes only the one line (or adds one).
/// </summary>
internal static class GameIni
{
    public enum Outcome { Set, AlreadySet, Foreign, Cleared, NotOurs }

    /// <summary>
    /// Gives <paramref name="key"/> in <paramref name="section"/> the value when it is empty or missing.
    /// A value that <paramref name="isOurs"/> accepts is left as is; any other value is Foreign and left alone.
    /// </summary>
    public static Outcome SetKey(byte[] input, string section, string key, string value, Func<string, bool> isOurs, out byte[] output)
    {
        output = input;
        Decode(input, out Encoding enc, out int bom, out string text);
        string[] lines = Regex.Split(text, @"(?<=\n)");
        string newline = text.Contains("\r\n") || !text.Contains('\n') ? "\r\n" : "\n";
        int sectionLine = -1;
        bool inSection = false;
        for (int i = 0; i < lines.Length; i++)
        {
            Match head = Regex.Match(lines[i], @"^\s*\[([^\]]*)\]");
            if (head.Success)
            {
                inSection = head.Groups[1].Value.Trim().Equals(section, StringComparison.OrdinalIgnoreCase);
                if (inSection && sectionLine < 0) sectionLine = i;
                continue;
            }
            if (!inSection) continue;
            Match kv = Regex.Match(lines[i], @"^(\s*" + Regex.Escape(key) + @"\s*=)(.*?)(\r?\n?)$", RegexOptions.IgnoreCase);
            if (!kv.Success) continue;
            string current = kv.Groups[2].Value;
            if (isOurs(current)) return Outcome.AlreadySet;
            if (current.Trim().Length != 0) return Outcome.Foreign;
            lines[i] = kv.Groups[1].Value + value + kv.Groups[3].Value;
            output = Encode(input, enc, bom, lines);
            return Outcome.Set;
        }
        var all = new List<string>(lines);
        if (sectionLine >= 0)
        {
            if (!all[sectionLine].EndsWith('\n')) all[sectionLine] += newline;  // header was the last line
            all.Insert(sectionLine + 1, key + "=" + value + newline);
        }
        else
        {
            if (all.Count > 0 && all[^1].Length > 0 && !all[^1].EndsWith('\n')) all[^1] += newline;
            all.Add("[" + section + "]" + newline);
            all.Add(key + "=" + value + newline);
        }
        output = Encode(input, enc, bom, all.ToArray());
        return Outcome.Set;
    }

    /// <summary>Empties the key when <paramref name="isOurs"/> accepts its value; otherwise NotOurs and no change.</summary>
    public static Outcome ClearKey(byte[] input, string section, string key, Func<string, bool> isOurs, out byte[] output)
    {
        output = input;
        Decode(input, out Encoding enc, out int bom, out string text);
        string[] lines = Regex.Split(text, @"(?<=\n)");
        bool inSection = false, changed = false;
        for (int i = 0; i < lines.Length; i++)
        {
            Match head = Regex.Match(lines[i], @"^\s*\[([^\]]*)\]");
            if (head.Success) { inSection = head.Groups[1].Value.Trim().Equals(section, StringComparison.OrdinalIgnoreCase); continue; }
            if (!inSection) continue;
            Match kv = Regex.Match(lines[i], @"^(\s*" + Regex.Escape(key) + @"\s*=)(.*?)(\r?\n?)$", RegexOptions.IgnoreCase);
            if (kv.Success && isOurs(kv.Groups[2].Value))
            {
                lines[i] = kv.Groups[1].Value + kv.Groups[3].Value;
                changed = true;
            }
        }
        if (!changed) return Outcome.NotOurs;
        output = Encode(input, enc, bom, lines);
        return Outcome.Cleared;
    }

    static void Decode(byte[] bytes, out Encoding enc, out int bom, out string text)
    {
        bom = 0;
        if (bytes.Length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) { enc = new UnicodeEncoding(false, false); bom = 2; }
        else if (bytes.Length >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) { enc = new UnicodeEncoding(true, false); bom = 2; }
        else if (bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) { enc = new UTF8Encoding(false); bom = 3; }
        else enc = Encoding.Latin1;
        text = enc.GetString(bytes, bom, bytes.Length - bom);
    }

    static byte[] Encode(byte[] original, Encoding enc, int bom, string[] lines)
    {
        byte[] body = enc.GetBytes(string.Concat(lines));
        byte[] output = new byte[bom + body.Length];
        Array.Copy(original, output, bom);
        body.CopyTo(output, bom);
        return output;
    }
}
