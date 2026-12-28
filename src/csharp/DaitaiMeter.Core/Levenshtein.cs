namespace DaitaiMeter.Core;

/// <summary>
/// レーベンシュタイン距離と、それを用いた名前の類似度。
/// </summary>
/// <remarks>
/// OCR は同じ名前でも 1 文字だけ読み違えることがあるため、名前の名寄せには
/// 完全一致ではなく類似度を使う。大文字小文字は区別しない。
/// </remarks>
public static class Levenshtein
{
    /// <summary>編集距離を求める。</summary>
    /// <param name="left">比較する文字列。</param>
    /// <param name="right">比較する文字列。</param>
    /// <returns>挿入・削除・置換の最小回数。</returns>
    public static int Distance(string left, string right)
    {
        ArgumentNullException.ThrowIfNull(left);
        ArgumentNullException.ThrowIfNull(right);

        if (left.Length == 0)
        {
            return right.Length;
        }

        if (right.Length == 0)
        {
            return left.Length;
        }

        var previous = new int[right.Length + 1];
        var current = new int[right.Length + 1];
        for (var j = 0; j <= right.Length; j++)
        {
            previous[j] = j;
        }

        for (var i = 1; i <= left.Length; i++)
        {
            current[0] = i;
            for (var j = 1; j <= right.Length; j++)
            {
                var cost = SameCharacter(left[i - 1], right[j - 1]) ? 0 : 1;
                var deletion = current[j - 1] + 1;
                var insertion = previous[j] + 1;
                var substitution = previous[j - 1] + cost;
                current[j] = Math.Min(Math.Min(deletion, insertion), substitution);
            }

            (previous, current) = (current, previous);
        }

        return previous[right.Length];
    }

    /// <summary>類似度を 0.0〜1.0 で求める。</summary>
    /// <param name="left">比較する文字列。</param>
    /// <param name="right">比較する文字列。</param>
    /// <returns>1.0 で完全一致、0.0 で全く似ていない。</returns>
    public static double Similarity(string left, string right)
    {
        var a = NameNormalizer.Normalize(left);
        var b = NameNormalizer.Normalize(right);

        if (a.Length == 0 && b.Length == 0)
        {
            return 1.0;
        }

        var longest = Math.Max(a.Length, b.Length);
        return 1.0 - ((double)Distance(a, b) / longest);
    }

    private static bool SameCharacter(char left, char right) =>
        left == right || char.ToUpperInvariant(left) == char.ToUpperInvariant(right);
}
