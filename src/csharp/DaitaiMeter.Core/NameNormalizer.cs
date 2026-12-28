using System.Text;

namespace DaitaiMeter.Core;

/// <summary>OCR が返した名前を比較できる形に整える。</summary>
public static class NameNormalizer
{
    /// <summary>前後の空白を落とし、途中の連続する空白を 1 つにまとめる。</summary>
    /// <param name="value">整える名前。<see langword="null"/> も受け付ける。</param>
    /// <returns>整えた名前。空のこともある。</returns>
    public static string Normalize(string? value)
    {
        if (string.IsNullOrWhiteSpace(value))
        {
            return string.Empty;
        }

        var builder = new StringBuilder(value.Length);
        var pendingSpace = false;
        foreach (var character in value)
        {
            if (char.IsWhiteSpace(character))
            {
                pendingSpace = builder.Length > 0;
                continue;
            }

            if (pendingSpace)
            {
                builder.Append(' ');
                pendingSpace = false;
            }

            builder.Append(character);
        }

        return builder.ToString();
    }
}
