namespace Ff14Dps.LogProcessing;

/// <summary>戦闘 1 回分の集計。</summary>
public sealed class Encounter
{
    /// <summary>1 から順に振られる識別子。</summary>
    public long Id { get; init; }

    /// <summary>最初の出来事の時刻 (ミリ秒)。</summary>
    public long StartMs { get; init; }

    /// <summary>最後の出来事の時刻 (ミリ秒)。</summary>
    public long EndMs { get; init; }

    /// <summary>まだ続いているか。</summary>
    public bool IsActive { get; init; }

    /// <summary>集計結果。</summary>
    public DpsSnapshot Snapshot { get; init; } = new();

    /// <summary>取り込んだ出来事の数。</summary>
    public int EventCount { get; init; }

    /// <summary>取り込んだダメージの数。</summary>
    public int DamageCount { get; init; }

    /// <summary>戦闘時間 (ミリ秒)。</summary>
    public long DurationMs => EndMs - StartMs;

    /// <summary>戦闘時間 (秒)。</summary>
    public double DurationSeconds => Snapshot.DurationSeconds;

    /// <summary>合計ダメージ。</summary>
    public long TotalDamage => Snapshot.TotalDamage;

    /// <summary>1 秒あたりの合計ダメージ。</summary>
    public double TotalDps => Snapshot.TotalDps;

    /// <summary>行為者ごとの集計。ダメージの多い順。</summary>
    public IReadOnlyList<ActorDps> Actors => Snapshot.Actors;

    /// <inheritdoc />
    public override string ToString() =>
        $"#{Id} {DurationSeconds:F1}s {TotalDamage} ({TotalDps:F1} dps){(IsActive ? " *" : string.Empty)}";
}
