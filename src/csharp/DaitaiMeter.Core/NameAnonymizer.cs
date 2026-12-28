namespace DaitaiMeter.Core;

/// <summary>
/// 行為者名を匿名ラベル (<c>Player A</c>, <c>Player B</c> …) に置き換える。
/// </summary>
/// <remarks>
/// <para>
/// ラベルは「初めて見た順」に振る。OCR は同じ名前でも読み違えることがあるので、
/// 既に知っている名前と <see cref="MatchThreshold"/> 以上の類似度なら同じ人とみなす。
/// </para>
/// <para>
/// <see cref="RegisteredName"/> を設定すると、その名前 (およびそれに似た名前) だけは
/// 匿名ラベルではなく登録名そのものを返す。ラベルの割り当ては登録名を飛ばすので、
/// 登録した人が <c>Player A</c> を占有することはない。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed class NameAnonymizer
{
    /// <summary>名前が分からなかったときに使うラベル。</summary>
    public const string UnknownLabel = "Player ?";

    /// <summary>同じ人とみなす類似度の既定値。</summary>
    public const double DefaultMatchThreshold = 0.65;

    /// <summary>上位2候補の差がこれ未満なら、誤った名寄せを避ける。</summary>
    public const double MinimumMatchMargin = 0.06;

    private readonly List<string> _seen = new();
    private readonly Dictionary<string, string> _labels = new(StringComparer.Ordinal);
    private string? _registeredName;

    /// <summary>同じ人とみなす類似度。既定は <see cref="DefaultMatchThreshold"/>。</summary>
    public double MatchThreshold { get; set; } = DefaultMatchThreshold;

    /// <summary>名前で表示する登録者。<see langword="null"/> なら全員を匿名にする。</summary>
    public string? RegisteredName
    {
        get => _registeredName;
        set
        {
            var normalized = NameNormalizer.Normalize(value);
            var next = normalized.Length == 0 ? null : normalized;
            if (string.Equals(next, _registeredName, StringComparison.Ordinal))
            {
                return;
            }

            _registeredName = next;
            Rebuild();
        }
    }

    /// <summary>これまでに見た名前 (整えた形、初出順)。</summary>
    public IReadOnlyList<string> KnownNames => _seen;

    /// <summary>名前を表示用のラベルに変換する。初めて見た名前は登録する。</summary>
    /// <param name="name">行為者名。</param>
    /// <param name="world">ワールド名。使わないが、呼び出し側の意図を残すために受け取る。</param>
    /// <returns>匿名ラベル、または登録名。</returns>
    public string Resolve(string? name, string? world = null)
    {
        var canonical = Canonicalize(name, world);
        return canonical is not null && _labels.TryGetValue(canonical, out var label)
            ? label
            : UnknownLabel;
    }

    /// <summary>OCR名を、既知の代表名へ補正する。新規名ならそのまま学習する。</summary>
    public string? Canonicalize(string? name, string? world = null)
    {
        var normalized = NameNormalizer.Normalize(name);
        if (normalized.Length == 0)
        {
            return null;
        }

        var canonical = FindMatch(normalized);
        if (canonical is null)
        {
            canonical = normalized;
            _seen.Add(canonical);
            Rebuild();
        }

        _ = world;
        return canonical;
    }

    /// <summary>この名前が登録者として扱われるか。</summary>
    /// <param name="name">行為者名。</param>
    /// <returns>登録者とみなせれば <see langword="true"/>。</returns>
    public bool IsRegistered(string? name)
    {
        if (_registeredName is not { Length: > 0 } registered)
        {
            return false;
        }

        var normalized = NameNormalizer.Normalize(name);
        return normalized.Length > 0 && Levenshtein.Similarity(normalized, registered) >= MatchThreshold;
    }

    /// <summary>見た名前の記録を捨てる。登録名は残る。</summary>
    public void Reset()
    {
        _seen.Clear();
        _labels.Clear();
    }

    /// <summary>通し番号を <c>A</c>, <c>B</c> … <c>Z</c>, <c>AA</c>, <c>AB</c> … のラベルにする。</summary>
    /// <param name="index">0 から始まる通し番号。</param>
    /// <returns><c>Player</c> に続くラベル。</returns>
    public static string LabelFor(int index)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(index);

        Span<char> buffer = stackalloc char[8];
        var position = buffer.Length;
        var value = index;
        do
        {
            buffer[--position] = (char)('A' + (value % 26));
            value = (value / 26) - 1;
        }
        while (value >= 0);

        return "Player " + new string(buffer[position..]);
    }

    private string? FindMatch(string normalized)
    {
        var fullMatch = FindBestMatch(normalized, static value => value);
        if (fullMatch is not null)
        {
            return fullMatch;
        }

        var nameOnly = RemoveWorld(normalized);
        var nameMatch = FindBestMatch(nameOnly, RemoveWorld);
        if (nameMatch is not null)
        {
            return nameMatch;
        }

        string? best = null;
        var bestScore = -1.0;
        var secondScore = -1.0;
        foreach (var known in _seen)
        {
            var at = known.IndexOf('@');
            if (at <= 0 || at >= known.Length - 1) continue;
            var knownName = known[..at];
            var knownWorld = known[(at + 1)..];
            if (!normalized.EndsWith(knownWorld, StringComparison.OrdinalIgnoreCase)) continue;
            var candidateName = normalized[..^knownWorld.Length];
            var score = Levenshtein.Similarity(candidateName, knownName);
            if (score > bestScore)
            {
                secondScore = bestScore;
                bestScore = score;
                best = known;
            }
            else if (score > secondScore)
            {
                secondScore = score;
            }
        }

        return bestScore >= MatchThreshold &&
            (secondScore < 0 || bestScore - secondScore >= MinimumMatchMargin)
            ? best
            : null;
    }

    private string? FindBestMatch(string value, Func<string, string> project)
    {
        string? best = null;
        var bestScore = -1.0;
        var secondScore = -1.0;
        foreach (var known in _seen)
        {
            var projected = project(known);
            if (string.Equals(projected, value, StringComparison.Ordinal))
            {
                return known;
            }

            var score = Levenshtein.Similarity(projected, value);
            if (score > bestScore)
            {
                secondScore = bestScore;
                bestScore = score;
                best = known;
            }
            else if (score > secondScore)
            {
                secondScore = score;
            }
        }

        return bestScore >= MatchThreshold &&
            (secondScore < 0 || bestScore - secondScore >= MinimumMatchMargin)
            ? best
            : null;
    }

    private static string RemoveWorld(string value)
    {
        var at = value.IndexOf('@');
        return at > 0 ? value[..at] : value;
    }

    private void Rebuild()
    {
        _labels.Clear();
        var next = 0;
        foreach (var name in _seen)
        {
            if (_registeredName is { Length: > 0 } registered &&
                Levenshtein.Similarity(name, registered) >= MatchThreshold)
            {
                _labels[name] = registered;
                continue;
            }

            _labels[name] = LabelFor(next++);
        }
    }
}
