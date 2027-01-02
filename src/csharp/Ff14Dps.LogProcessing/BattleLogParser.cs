using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;

namespace Ff14Dps.LogProcessing;

/// <summary>1 行を解釈した結果の種類。</summary>
public enum LogLineKind
{
    /// <summary>空行。</summary>
    Empty = 0,

    /// <summary>出来事を取り出せた。</summary>
    Event,

    /// <summary>アクションの宣言だけで、結果は次の行以降に現れる。</summary>
    ActionDeclaration,

    /// <summary>解釈できなかった。</summary>
    Unparsed,
}

/// <summary>1 行を解釈した結果。</summary>
public sealed class LogParseResult
{
    /// <summary>結果なし。</summary>
    public static readonly LogParseResult Empty = new() { Kind = LogLineKind.Empty };

    /// <summary>取り出せた出来事。1 行に複数含まれることがある。</summary>
    public IReadOnlyList<CombatEvent> Events { get; init; } = Array.Empty<CombatEvent>();

    /// <summary>行の種類。</summary>
    public LogLineKind Kind { get; init; }
}

/// <summary>
/// OCR が返したバトルログ 1 行を <see cref="CombatEvent"/> に変換する。
/// </summary>
/// <remarks>
/// <para>
/// パーサーを C# に置く決定に伴い、DLL は折り返しの結合・アイコン種別・
/// タイムスタンプの有無までを済ませて <see cref="LogRecord"/> を渡す。
/// 文字列の解釈はすべてここで行う。
/// </para>
/// <para>
/// 1 つのレコードに複数のログが結合されている場合があるため、
/// <c>⇒</c> で分割してから各断片を独立に解釈する。
/// </para>
/// <para>
/// アクションの宣言だけの行 (<c>Xの「Y」</c>) は結果を持たないので
/// <see cref="LogLineKind.ActionDeclaration"/> を返し、行為者とアクション名を
/// 次の行のために保持する。保持した内容は <see cref="PendingLifetimeMs"/> を
/// 超えると破棄する。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed partial class BattleLogParser
{
    /// <summary>宣言だけの行を保持しておく時間 (ミリ秒)。</summary>
    public const long PendingLifetimeMs = 5000;

    private const string AutoAttackName = "攻撃";

    private static readonly string[] FlagWords =
    {
        "クリティカル&ダイレクトヒット",
        "クリティカル",
        "ダイレクトヒット",
        "受け流した",
        "受け流し",
        "回避",
        "ミス",
    };

    private static readonly string[] NameNoiseTokens =
    {
        "[PHYS]",
        "[MAG]",
        "[SPEC]",
        "[BUFF]",
        "[DEBUFF]",
        "[POP]",
        "[HQ]",
    };

    private const int MaxPendingDeclarations = 8;
    private readonly List<PendingDeclaration> _pendingDeclarations = new();
    private string? _pendingSource;
    private string? _pendingAction;
    private long _pendingTimestampMs = long.MinValue;
    private string? _recentTarget;
    private long _recentTargetTimestampMs = long.MinValue;

    /// <summary>宣言だけの行を保持した回数。</summary>
    public int ActionDeclarationCount { get; private set; }

    /// <summary>解釈できなかった行の数。</summary>
    public int UnparsedCount { get; private set; }

    /// <summary>宣言行が欠けた木人ダメージで使う登録済みプレイヤー名。</summary>
    public string? DummySourceFallback { get; set; }

    /// <summary>保持している行為者。無ければ <see langword="null"/>。</summary>
    public string? PendingSource => _pendingSource;

    /// <summary>保持しているアクション名。無ければ <see langword="null"/>。</summary>
    public string? PendingAction => _pendingAction;

    /// <summary>保持している宣言を破棄する。</summary>
    public void Reset()
    {
        _pendingDeclarations.Clear();
        _pendingSource = null;
        _pendingAction = null;
        _pendingTimestampMs = long.MinValue;
        _recentTarget = null;
        _recentTargetTimestampMs = long.MinValue;
        ActionDeclarationCount = 0;
        UnparsedCount = 0;
    }

    /// <summary>確定ログ 1 件を解釈し、取り出せた出来事だけを返す。</summary>
    public IReadOnlyList<CombatEvent> Parse(LogRecord record) => ParseDetailed(record).Events;

    /// <summary>確定ログ 1 件を解釈する。</summary>
    public LogParseResult ParseDetailed(LogRecord record)
    {
        ArgumentNullException.ThrowIfNull(record);
        return ParseDetailed(record.Text, record.FirstSeenMs, record.DamageType, record.Uncertain, record.Notes);
    }

    /// <summary>テキスト 1 行を解釈し、取り出せた出来事だけを返す。</summary>
    public IReadOnlyList<CombatEvent> Parse(
        string text,
        long timestampMs,
        int recordDamageType = -1,
        bool uncertain = false,
        IReadOnlyList<string>? notes = null)
        => ParseDetailed(text, timestampMs, recordDamageType, uncertain, notes).Events;

    /// <summary>テキスト 1 行を解釈する。</summary>
    public LogParseResult ParseDetailed(
        string text,
        long timestampMs,
        int recordDamageType = -1,
        bool uncertain = false,
        IReadOnlyList<string>? notes = null)
    {
        var events = new List<CombatEvent>();
        var sawDeclaration = false;
        var sawUnparsed = false;

        foreach (var segment in SplitSegments(text))
        {
            var outcome = ParseSegment(segment, timestampMs, recordDamageType, uncertain, notes);
            switch (outcome.Kind)
            {
                case LogLineKind.Event:
                    events.AddRange(outcome.Events);
                    break;
                case LogLineKind.ActionDeclaration:
                    sawDeclaration = true;
                    ActionDeclarationCount++;
                    break;
                case LogLineKind.Unparsed:
                    sawUnparsed = true;
                    UnparsedCount++;
                    break;
            }
        }

        if (events.Count > 0)
        {
            return new LogParseResult { Events = events, Kind = LogLineKind.Event };
        }

        if (sawDeclaration)
        {
            return new LogParseResult { Kind = LogLineKind.ActionDeclaration };
        }

        if (sawUnparsed)
        {
            return new LogParseResult { Kind = LogLineKind.Unparsed };
        }

        return LogParseResult.Empty;
    }
    private LogParseResult ParseSegment(
        string raw,
        long timestampMs,
        int recordDamageType,
        bool uncertain,
        IReadOnlyList<string>? notes)
    {
        var text = Normalize(raw);
        if (text.Length == 0)
        {
            return LogParseResult.Empty;
        }

        var (flags, body) = ExtractFlags(text);
        if (body.Length == 0)
        {
            return LogParseResult.Empty;
        }

        var noteList = notes ?? Array.Empty<string>();

        var match = BuffFadePattern().Match(body);
        if (!match.Success)
        {
            // OCR が「の「」を落とした行は、効果名の先頭に付くアイコンの
            // トークンを手掛かりに区切る。
            match = BuffFadeIconPattern().Match(body);
        }

        if (match.Success)
        {
            return Event(Create(
                CombatEventType.BuffFade, timestampMs, raw, uncertain, noteList,
                target: StripTrailingParticle(CleanName(match.Groups["target"].Value)),
                action: CleanAction(match.Groups["buff"].Value)));
        }

        match = CastInterruptedPattern().Match(body);
        if (match.Success)
        {
            return Event(Create(
                CombatEventType.CastInterrupted, timestampMs, raw, uncertain, noteList,
                source: CleanName(match.Groups["src"].Value),
                action: CleanAction(match.Groups["act"].Value)));
        }

        match = PreparationPattern().Match(body);
        if (!match.Success)
        {
            match = SourceLessPreparationPattern().Match(body);
        }

        if (match.Success)
        {
            var source = match.Groups["src"].Success
                ? CleanName(match.Groups["src"].Value)
                : null;
            var action = CleanAction(match.Groups["act"].Value);
            RememberPending(source, action, timestampMs);
            return Event(Create(
                CombatEventType.Preparation, timestampMs, raw, uncertain, noteList,
                source: source,
                action: action));
        }

        match = CastPattern().Match(body);
        if (!match.Success)
        {
            match = DamagedCastPattern().Match(body);
        }

        if (match.Success)
        {
            var source = CleanName(match.Groups["src"].Value);
            var action = CleanAction(match.Groups["act"].Value);
            RememberPending(source, action, timestampMs);
            return Event(Create(
                CombatEventType.Cast, timestampMs, raw, uncertain, noteList,
                source: source,
                action: action));
        }

        match = HealPattern().Match(body);
        if (match.Success)
        {
            var resource = match.Groups["res"].Value == "MP" ? HealResource.Mp : HealResource.Hp;
            var healer = CleanName(match.Groups["src"].Value);
            return Event(Create(
                CombatEventType.Heal, timestampMs, raw, uncertain, noteList,
                source: healer,
                target: healer,
                action: match.Groups["act"].Success ? CleanAction(match.Groups["act"].Value) : null,
                value: ParseNumber(match.Groups["value"].Value),
                resource: resource,
                crit: flags.Critical,
                directHit: flags.DirectHit));
        }

        match = BuffGainPattern().Match(body);
        if (!match.Success)
        {
            match = BuffGainIconPattern().Match(body);
        }

        if (match.Success)
        {
            return Event(Create(
                CombatEventType.BuffGain, timestampMs, raw, uncertain, noteList,
                target: StripTrailingParticle(CleanName(match.Groups["target"].Value)),
                action: CleanAction(match.Groups["buff"].Value)));
        }

        match = EnmityPattern().Match(body);
        if (match.Success)
        {
            var pending = GetLatestPending(timestampMs);
            return Event(Create(
                CombatEventType.Enmity, timestampMs, raw, uncertain, noteList,
                source: pending?.Source,
                target: CleanName(match.Groups["target"].Value),
                action: pending?.Action));
        }

        match = DamageValuePattern().Match(body);
        if (match.Success)
        {
            return Event(ParseDamage(body, match, flags, timestampMs, raw, recordDamageType, uncertain, noteList));
        }

        var declaration = ActionDeclarationPattern().Matches(body).LastOrDefault();
        var autoAttack = AutoAttackDeclarationPattern().Matches(body).LastOrDefault();
        if (declaration is null)
        {
            var damagedDeclaration = DamagedActionDeclarationPattern().Match(body);
            declaration = damagedDeclaration.Success ? damagedDeclaration : null;
        }

        if (declaration is not null && (autoAttack is null || declaration.Index >= autoAttack.Index))
        {
            var source = CleanName(declaration.Groups["src"].Value);
            var action = CleanAction(declaration.Groups["act"].Value);
            var previous = FindLatestPending(timestampMs, action);
            if (IsMixedPlayerOcrDamage(source) &&
                previous is not null &&
                LooksLikePlayerTarget(previous.Source))
            {
                source = previous.Source;
            }

            RememberPending(source, action, timestampMs);
            if (action is not null &&
                (!LooksLikePlayerTarget(source) ||
                 action.StartsWith("サモン・", StringComparison.Ordinal) ||
                 string.Equals(action, "分身の術", StringComparison.Ordinal) ||
                 string.Equals(action, "影身具現", StringComparison.Ordinal) ||
                 string.Equals(action, "オートマトン・クイーン", StringComparison.Ordinal) ||
                 string.Equals(action, "リタージー・オブ・ベル", StringComparison.Ordinal) ||
                 string.Equals(action, "アーサリースター", StringComparison.Ordinal)))
            {
                return Event(Create(
                    CombatEventType.Cast, timestampMs, raw, uncertain, noteList,
                    source: source,
                    action: action));
            }

            return new LogParseResult { Kind = LogLineKind.ActionDeclaration };
        }

        if (autoAttack is not null)
        {
            RememberPending(CleanName(autoAttack.Groups["src"].Value), AutoAttackName, timestampMs);
            return new LogParseResult { Kind = LogLineKind.ActionDeclaration };
        }

        match = StandalonePlayerNamePattern().Match(body);
        if (match.Success)
        {
            RememberPending(CleanName(match.Groups["src"].Value), null, timestampMs);
            return new LogParseResult { Kind = LogLineKind.ActionDeclaration };
        }

        return new LogParseResult { Kind = LogLineKind.Unparsed };
    }

    private CombatEvent ParseDamage(
        string body,
        Match match,
        FlagSet flags,
        long timestampMs,
        string raw,
        int recordDamageType,
        bool uncertain,
        IReadOnlyList<string> notes)
    {
        var value = ParseNumber(match.Groups["value"].Value);
        var damageType = ParseDamageType(match.Groups["dt"].Value, recordDamageType);
        var modifier = ParseModifier(match.Groups["mod"].Value);

        // ダメージ量より前は「行為者の宣言 + 対象」なので、宣言部分を切り離してから
        // 残りを対象名として扱う。対象の助詞 (に / は) は表記が揺れるので落とす。
        var prefix = body[..match.Index];
        string? source = null;
        string? action = null;

        var declaration = ActionPrefixPattern().Matches(prefix).LastOrDefault();
        var autoAttack = AutoAttackPrefixPattern().Matches(prefix).LastOrDefault();
        if (declaration is not null && (autoAttack is null || declaration.Index >= autoAttack.Index))
        {
            source = CleanName(declaration.Groups["src"].Value);
            action = CleanAction(declaration.Groups["act"].Value);
            var previous = FindLatestPending(timestampMs, action);
            if (IsMixedPlayerOcrDamage(source) &&
                previous is not null &&
                LooksLikePlayerTarget(previous.Source))
            {
                source = previous.Source;
            }

            prefix = prefix[(declaration.Index + declaration.Length)..];
            RememberPending(source, action, timestampMs);
        }
        else if (autoAttack is not null)
        {
            source = CleanName(autoAttack.Groups["src"].Value);
            action = AutoAttackName;
            prefix = prefix[(autoAttack.Index + autoAttack.Length)..];
            RememberPending(source, action, timestampMs);
        }

        var target = CleanName(StripTargetParticle(prefix, flags.Parried));
        var recentTarget = TakeRecentTarget(timestampMs);
        var isExplicitEnemyName = target.Contains("テミス", StringComparison.Ordinal) ||
            target.Contains("ヒッポカムポス", StringComparison.Ordinal) ||
            target.Contains("ゼレニア", StringComparison.Ordinal);
        var isTargetFragment = !isExplicitEnemyName && (target.Length <= 2 ||
            target.All(character => char.IsPunctuation(character) || character == '・'));
        if (target.Length == 0 || (isTargetFragment && recentTarget is not null))
        {
            target = recentTarget;
        }
        else
        {
            RememberTarget(target, timestampMs);
        }

        source ??= TakePendingSource(timestampMs);
        action ??= TakePendingAction(timestampMs);
        if (source is null && IsTrainingDummyTarget(target))
        {
            source = DummySourceFallback;
        }

        return Create(
            CombatEventType.Damage, timestampMs, raw, uncertain, notes,
            source: source,
            target: target,
            action: action,
            value: value,
            damageType: damageType,
            crit: flags.Critical,
            directHit: flags.DirectHit,
            parried: flags.Parried,
            modifier: modifier);
    }
    private static LogParseResult Event(CombatEvent combatEvent) =>
        new() { Events = new[] { combatEvent }, Kind = LogLineKind.Event };

    private static CombatEvent Create(
        CombatEventType type,
        long timestampMs,
        string raw,
        bool uncertain,
        IReadOnlyList<string> notes,
        string? source = null,
        string? target = null,
        string? action = null,
        long value = 0,
        DamageType damageType = DamageType.Unknown,
        HealResource resource = HealResource.None,
        bool crit = false,
        bool directHit = false,
        bool parried = false,
        int? modifier = null) => new()
        {
            Type = type,
            Source = source,
            Target = target,
            Action = action,
            Value = value,
            DamageType = damageType,
            Resource = resource,
            IsCritical = crit,
            IsDirectHit = directHit,
            IsParried = parried,
            ModifierPercent = modifier,
            TimestampMs = timestampMs,
            RawText = raw,
            Uncertain = uncertain,
            Notes = notes,
        };

    private void RememberPending(string? source, string? action, long timestampMs)
    {
        if (string.IsNullOrWhiteSpace(source)) return;
        _pendingDeclarations.RemoveAll(candidate => timestampMs - candidate.TimestampMs > PendingLifetimeMs);
        _pendingDeclarations.Add(new PendingDeclaration(source, action, timestampMs));
        if (_pendingDeclarations.Count > MaxPendingDeclarations)
        {
            _pendingDeclarations.RemoveAt(0);
        }
        _pendingSource = source;
        _pendingAction = action;
        _pendingTimestampMs = timestampMs;
    }

    private PendingDeclaration? FindLatestPending(long timestampMs, string? action)
    {
        _pendingDeclarations.RemoveAll(candidate => timestampMs - candidate.TimestampMs > PendingLifetimeMs);
        for (var index = _pendingDeclarations.Count - 1; index >= 0; index--)
        {
            var candidate = _pendingDeclarations[index];
            if (string.Equals(candidate.Action, action, StringComparison.Ordinal))
            {
                return candidate;
            }
        }

        return null;
    }

    private PendingDeclaration? GetLatestPending(long timestampMs)
    {
        _pendingDeclarations.RemoveAll(candidate => timestampMs - candidate.TimestampMs > PendingLifetimeMs);
        if (_pendingDeclarations.Count == 0)
        {
            ClearPending();
            return null;
        }

        var latest = _pendingDeclarations[^1];
        _pendingSource = latest.Source;
        _pendingAction = latest.Action;
        _pendingTimestampMs = latest.TimestampMs;
        return latest;
    }

    private string? TakePendingSource(long timestampMs) => GetLatestPending(timestampMs)?.Source;

    private string? TakePendingAction(long timestampMs) => GetLatestPending(timestampMs)?.Action;

    private void RememberTarget(string target, long timestampMs)
    {
        if (string.IsNullOrWhiteSpace(target) || LooksLikePlayerTarget(target)) return;
        _recentTarget = target;
        _recentTargetTimestampMs = timestampMs;
    }

    private static bool IsMixedPlayerOcrDamage(string source)
    {
        var latin = 0;
        var japanese = 0;
        foreach (var character in source)
        {
            if (character is >= 'A' and <= 'Z' or >= 'a' and <= 'z') latin++;
            else if (character is >= '\u3040' and <= '\u30ff' or >= '\u3400' and <= '\u9fff') japanese++;
        }

        return latin >= 3 && japanese >= 1;
    }

    private static bool LooksLikePlayerTarget(string target)
    {
        if (target.Contains('@', StringComparison.Ordinal)) return true;
        var identity = ActorIdentity.Parse(target).Name;
        var latin = 0;
        var other = 0;
        foreach (var character in identity)
        {
            if (character is >= 'A' and <= 'Z' or >= 'a' and <= 'z') latin++;
            else if (char.IsLetter(character)) other++;
        }
        return latin >= 3 && latin >= other;
    }

    private string? TakeRecentTarget(long timestampMs) =>
        _recentTargetTimestampMs != long.MinValue && timestampMs - _recentTargetTimestampMs <= PendingLifetimeMs
            ? _recentTarget
            : null;

    private void ClearPending()
    {
        _pendingDeclarations.Clear();
        _pendingSource = null;
        _pendingAction = null;
        _pendingTimestampMs = long.MinValue;
    }

    private sealed record PendingDeclaration(string Source, string? Action, long TimestampMs);

    /// <summary>1 レコードに結合された複数のログを矢印で分割する。</summary>
    private static IEnumerable<string> SplitSegments(string text)
    {
        if (string.IsNullOrEmpty(text))
        {
            yield break;
        }

        var separated = ConcatenatedLogBoundaryPattern().Replace(text, "$0⇒");
        separated = FollowingPlayerActionBoundaryPattern().Replace(separated, "$0⇒");
        foreach (var segment in SegmentSeparatorPattern().Split(separated))
        {
            if (segment.Length == 0) continue;
            var damageMatches = DamageValuePattern().Matches(segment);
            if (damageMatches.Count <= 1)
            {
                yield return segment;
                continue;
            }

            var start = 0;
            foreach (Match damage in damageMatches)
            {
                var end = damage.Index + damage.Length;
                var chunk = segment[start..end];
                if (chunk.Length > 0) yield return chunk;
                start = end;
            }
            if (start < segment.Length) yield return segment[start..];
        }
    }

    /// <summary>OCR の表記揺れを吸収する。</summary>
    private static string Normalize(string text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return string.Empty;
        }

        var builder = new StringBuilder(text.Length);
        foreach (var ch in text)
        {
            builder.Append(ch switch
            {
                >= '０' and <= '９' => (char)('0' + (ch - '０')),
                '，' => ',',
                '．' => '.',
                '！' => '!',
                '＆' => '&',
                '％' => '%',
                '（' => '(',
                '）' => ')',
                '＋' => '+',
                '－' or '−' => '-',
                '　' => ' ',
                _ => ch,
            });
        }

        var normalized = builder.ToString();
        normalized = normalized.Replace("[POP]", string.Empty, StringComparison.Ordinal);
        normalized = SplitHpPattern().Replace(normalized, "HP");
        normalized = SplitMpPattern().Replace(normalized, "MP");
        normalized = normalized.Replace("にに", "に", StringComparison.Ordinal);
        return normalized.Trim();
    }

    /// <summary>行からクリティカルなどの表記を取り除き、取り除いた内容を返す。</summary>
    private static (FlagSet Flags, string Body) ExtractFlags(string text)
    {
        var flags = default(FlagSet);
        var body = text;

        foreach (var word in FlagWords)
        {
            if (!body.Contains(word, StringComparison.Ordinal) ||
                (word == "ミス" && body.Contains("テミス", StringComparison.Ordinal)))
            {
                continue;
            }

            switch (word)
            {
                case "クリティカル&ダイレクトヒット":
                    flags.Critical = true;
                    flags.DirectHit = true;
                    break;
                case "クリティカル":
                    flags.Critical = true;
                    break;
                case "ダイレクトヒット":
                    flags.DirectHit = true;
                    break;
                case "受け流した":
                case "受け流し":
                    flags.Parried = true;
                    break;
                case "回避":
                    flags.Evaded = true;
                    break;
                case "ミス":
                    flags.Missed = true;
                    break;
            }

            body = body.Replace(word, string.Empty, StringComparison.Ordinal);
        }

        body = body.Replace("!", string.Empty, StringComparison.Ordinal).Trim();
        return (flags, body);
    }

    /// <summary>対象名の後ろに付いた助詞を落とす。</summary>
    private static string StripTargetParticle(string text, bool parried)
    {
        var trimmed = text.Trim();
        foreach (var knownTarget in new[] { "ヒッポカムポス", "ゼレニア" })
        {
            if (trimmed.Contains(knownTarget, StringComparison.Ordinal))
            {
                return knownTarget;
            }
        }
        trimmed = trimmed.TrimStart('→', '-', 'ー', '×', '・', '「', '」');
        while (trimmed.Length > 0 && trimmed[^1] is 'に' or '×' or 'ー' or '→')
        {
            trimmed = trimmed[..^1].TrimEnd();
        }

        if (parried && trimmed.EndsWith('は'))
        {
            trimmed = trimmed[..^1];
        }

        return trimmed.Trim();
    }

    /// <summary>対象名の後ろに残った助詞を落とす。</summary>
    private static string StripTrailingParticle(string text)
    {
        var trimmed = text.Trim();
        while (trimmed.Length > 0 && trimmed[^1] is 'に' or 'の' or 'は' or 'が' or 'を')
        {
            trimmed = trimmed[..^1].TrimEnd();
        }

        return trimmed;
    }

    /// <summary>名前からアイコンのトークンと末尾の句点を落とす。</summary>
    private static string CleanName(string text)
    {
        var cleaned = text;
        foreach (var token in NameNoiseTokens)
        {
            cleaned = cleaned.Replace(token, string.Empty, StringComparison.Ordinal);
        }

        cleaned = cleaned.Trim().TrimEnd('。', '.', '、', ',');
        var playerSuffix = EmbeddedPlayerSuffixPattern().Match(cleaned);
        if (playerSuffix.Success && playerSuffix.Index > 0 &&
            cleaned[..playerSuffix.Index].Any(character => char.IsLetter(character) && character > 127))
        {
            cleaned = playerSuffix.Value;
        }
        return cleaned;
    }

    /// <summary>アクション名からアイコンのトークンと末尾の句点を落とす。</summary>
    private static string CleanAction(string text)
    {
        var cleaned = CleanName(text);
        var open = cleaned.LastIndexOf('「');
        var close = cleaned.LastIndexOf('」');
        if (open >= 0 && close > open)
        {
            return cleaned[(open + 1)..close].Trim();
        }
        return cleaned;
    }

    private static bool IsTrainingDummyTarget(string? target) =>
        target is not null && target.Contains("木人", StringComparison.Ordinal);

    private static long ParseNumber(string text)
    {
        var digits = text.Replace(",", string.Empty, StringComparison.Ordinal);
        return long.TryParse(digits, NumberStyles.None, CultureInfo.InvariantCulture, out var value) ? value : 0;
    }

    private static int? ParseModifier(string text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return null;
        }

        var digits = text.Trim('(', ')', '%');
        return int.TryParse(digits, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out var value)
            ? value
            : null;
    }

    private static DamageType ParseDamageType(string token, int recordDamageType) => token switch
    {
        "[PHYS]" => DamageType.Physical,
        "[MAG]" => DamageType.Magical,
        "[SPEC]" => DamageType.Special,
        _ => recordDamageType switch
        {
            0 => DamageType.None,
            1 => DamageType.Physical,
            2 => DamageType.Magical,
            3 => DamageType.Special,
            _ => DamageType.Unknown,
        },
    };

    private struct FlagSet
    {
        public bool Critical;
        public bool DirectHit;
        public bool Parried;
        public bool Evaded;
        public bool Missed;
    }

    [GeneratedRegex("[⇒→]")]
    private static partial Regex SegmentSeparatorPattern();

    [GeneratedRegex("ダメージ[。]?(?=[A-Za-z][A-Za-z .'-]{2,})")]
    private static partial Regex ConcatenatedLogBoundaryPattern();

    [GeneratedRegex("[。](?=[A-Za-z][A-Za-z .'-]{2,}(?:@[A-Za-z][A-Za-z .'-]{2,})?の(?:「|攻撃))")]
    private static partial Regex FollowingPlayerActionBoundaryPattern();

    [GeneratedRegex("[A-Za-z][A-Za-z .'-]{2,}(?:@[A-Za-z][A-Za-z .'-]{2,})?")]
    private static partial Regex EmbeddedPlayerSuffixPattern();

    [GeneratedRegex("(?<![A-Za-z])H\\s+P(?=回復)")]
    private static partial Regex SplitHpPattern();

    [GeneratedRegex("(?<![A-Za-z])M\\s+P(?=回復)")]
    private static partial Regex SplitMpPattern();

    [GeneratedRegex("^(?<target>[^「」]+?)の「(?<buff>[^」]*)」が切れた")]
    private static partial Regex BuffFadePattern();

    [GeneratedRegex("^(?<src>[^「」]+?)は「(?<act>[^」]*)」の詠唱を中断した")]
    private static partial Regex CastInterruptedPattern();

    [GeneratedRegex("^(?<src>[^「」]+?)は「(?<act>[^」]*)」の構え")]
    private static partial Regex PreparationPattern();

    [GeneratedRegex("^「(?<act>[^」]*)」の構え")]
    private static partial Regex SourceLessPreparationPattern();

    [GeneratedRegex("^(?<src>[^「」]+?)は「(?<act>[^」]*)」を唱えた")]
    private static partial Regex CastPattern();

    [GeneratedRegex("^(?<src>[^は]+?)は(?<act>[^。]*)?(?:唱えた|号した)[。]?$")]
    private static partial Regex DamagedCastPattern();

    [GeneratedRegex("^(?<src>[^「」]+?)は(?:「(?<act>[^」]*)」により)?(?<value>[0-9][0-9,]*)(?<res>HP|MP)回[復後行複]")]
    private static partial Regex HealPattern();

    [GeneratedRegex("^(?<target>[^「」]+?)[にの]?「(?<buff>[^」]*)」?の効果")]
    private static partial Regex BuffGainPattern();

    [GeneratedRegex("^(?<target>[^「」]+?)(?<buff>\\[(?:BUFF|DEBUFF|HQ)\\][^」]*)」?の効果")]
    private static partial Regex BuffGainIconPattern();

    [GeneratedRegex("^(?<target>[^「」]+?)(?<buff>\\[(?:BUFF|DEBUFF|HQ)\\][^」]*)」が切れた")]
    private static partial Regex BuffFadeIconPattern();

    [GeneratedRegex("^(?<target>[^「」]+?)の敵視をアップ")]
    private static partial Regex EnmityPattern();

    [GeneratedRegex("(?<dt>\\[(?:PHYS|MAG|SPEC)\\])?(?<value>[0-9][0-9,]*)(?<mod>\\([+-][0-9]+%\\))?(?:ダメージ|ダージ|ダー|×[ー-])")]
    private static partial Regex DamageValuePattern();

    [GeneratedRegex("(?<src>[^「」。⇒]+?)の「(?<act>[^」]*)」")]
    private static partial Regex ActionDeclarationPattern();

    [GeneratedRegex("^(?<src>[A-Za-z][A-Za-z .'-]{3,})(?<act>.*(?:「|『|」|唱えた|号した|を).*)$")]
    private static partial Regex DamagedActionDeclarationPattern();

    [GeneratedRegex("(?<src>[^「」。⇒]+?)の攻撃")]
    private static partial Regex AutoAttackDeclarationPattern();

    [GeneratedRegex("^(?<src>[A-Za-z][A-Za-z .'-]{2,}(?:@[A-Za-z][A-Za-z .'-]*)?)$")]
    private static partial Regex StandalonePlayerNamePattern();

    [GeneratedRegex("(?<src>[^「」。⇒]+?)の「(?<act>[^」]*)」")]
    private static partial Regex ActionPrefixPattern();

    [GeneratedRegex("(?<src>[^「」。⇒]+?)の攻撃")]
    private static partial Regex AutoAttackPrefixPattern();
}