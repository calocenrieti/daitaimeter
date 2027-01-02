namespace Ff14Dps.LogProcessing;

/// <summary>バトルログ 1 行から取り出した出来事の種類。</summary>
public enum CombatEventType
{
    /// <summary>解釈できなかった。</summary>
    Unknown = 0,

    /// <summary>ダメージを与えた。</summary>
    Damage,

    /// <summary>HP または MP を回復した。</summary>
    Heal,

    /// <summary>効果が付与された。</summary>
    BuffGain,

    /// <summary>効果が切れた。</summary>
    BuffFade,

    /// <summary>アクションを唱えた。</summary>
    Cast,

    /// <summary>アクションの詠唱を中断した。</summary>
    CastInterrupted,

    /// <summary>攻撃などの構えに入った。</summary>
    Preparation,

    /// <summary>敵視が上昇した。</summary>
    Enmity,
}

/// <summary>
/// ダメージの種別。<c>RawLogRecord.damage_type</c> と同じ値を使う。
/// </summary>
public enum DamageType
{
    /// <summary>不明。</summary>
    Unknown = -1,

    /// <summary>種別のアイコンが無かった。</summary>
    None = 0,

    /// <summary>物理 (<c>[PHYS]</c>)。</summary>
    Physical = 1,

    /// <summary>魔法 (<c>[MAG]</c>)。</summary>
    Magical = 2,

    /// <summary>特殊 (<c>[SPEC]</c>)。</summary>
    Special = 3,
}

/// <summary>回復の対象。</summary>
public enum HealResource
{
    /// <summary>不明。</summary>
    None = 0,

    /// <summary>HP。</summary>
    Hp,

    /// <summary>MP。</summary>
    Mp,
}

/// <summary>
/// バトルログ 1 行から取り出した出来事。
/// </summary>
/// <remarks>
/// 1 行に複数の出来事が結合されている場合があるため、
/// <see cref="BattleLogParser"/> は 1 行から 0 件以上の <see cref="CombatEvent"/> を返す。
/// </remarks>
public sealed class CombatEvent
{
    /// <summary>出来事の種類。</summary>
    public CombatEventType Type { get; init; }

    /// <summary>行為者。分からない場合は <see langword="null"/>。</summary>
    public string? Source { get; init; }

    /// <summary>対象。分からない場合は <see langword="null"/>。</summary>
    public string? Target { get; init; }

    /// <summary>アクション名。分からない場合は <see langword="null"/>。</summary>
    public string? Action { get; init; }

    /// <summary>ダメージ量または回復量。</summary>
    public long Value { get; init; }

    /// <summary>ダメージ種別。</summary>
    public DamageType DamageType { get; init; } = DamageType.Unknown;

    /// <summary>回復の対象。</summary>
    public HealResource Resource { get; init; }

    /// <summary>クリティカルだったか。</summary>
    public bool IsCritical { get; init; }

    /// <summary>ダイレクトヒットだったか。</summary>
    public bool IsDirectHit { get; init; }

    /// <summary>受け流されたか。</summary>
    public bool IsParried { get; init; }

    /// <summary>軽減率 (<c>-15</c> など)。表記が無ければ <see langword="null"/>。</summary>
    public int? ModifierPercent { get; init; }

    /// <summary>元のログ行が最初に画面で観測された時刻 (ミリ秒)。</summary>
    public long TimestampMs { get; init; }

    /// <summary>元になった行のテキスト。</summary>
    public string RawText { get; init; } = string.Empty;

    /// <summary>OCR 結果が不確かだったか。</summary>
    public bool Uncertain { get; init; }

    /// <summary>不確かと判定された理由。</summary>
    public IReadOnlyList<string> Notes { get; init; } = Array.Empty<string>();

    /// <inheritdoc />
    public override string ToString() => Type switch
    {
        CombatEventType.Damage =>
            $"{Source ?? "?"} -> {Target ?? "?"} {Value} ({DamageType})",
        CombatEventType.Heal =>
            $"{Source ?? "?"} +{Value} {Resource}",
        CombatEventType.BuffGain => $"{Target ?? "?"} +{Action}",
        CombatEventType.BuffFade => $"{Target ?? "?"} -{Action}",
        CombatEventType.Cast => $"{Source ?? "?"} cast {Action}",
        CombatEventType.CastInterrupted => $"{Source ?? "?"} interrupted {Action}",
        CombatEventType.Preparation => $"{Source ?? "?"} preparing {Action}",
        CombatEventType.Enmity => $"{Target ?? "?"} enmity",
        _ => RawText,
    };
}