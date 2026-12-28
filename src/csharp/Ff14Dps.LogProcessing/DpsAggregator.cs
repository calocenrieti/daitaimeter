namespace Ff14Dps.LogProcessing;

/// <summary>行為者 1 人分の集計結果。</summary>
public sealed class ActorDps
{
    /// <summary>行為者名 (ワールドを除く)。</summary>
    public string Name { get; init; } = string.Empty;

    /// <summary>ワールド名。分からなければ <see langword="null"/>。</summary>
    public string? World { get; init; }

    /// <summary>表示用の名前。ワールドがあれば <c>名前@ワールド</c>。</summary>
    public string DisplayName => World is null ? Name : Name + ActorIdentity.WorldSeparator + World;

    /// <summary>合計ダメージ。ペットの分も含む。</summary>
    public long Damage { get; init; }

    /// <summary>うちペットが出したダメージ。</summary>
    public long PetDamage { get; init; }

    /// <summary>1 秒あたりのダメージ。</summary>
    public double Dps { get; init; }

    /// <summary>全体に占める割合 (0.0〜1.0)。</summary>
    public double Share { get; init; }

    /// <summary>この行為者自身がペットで、持ち主が分からない場合に <see langword="true"/>。</summary>
    public bool IsPet { get; init; }

    /// <inheritdoc />
    public override string ToString() => $"{DisplayName} {Damage} ({Dps:F1} dps, {Share:P1})";
}

/// <summary>ある時点での集計結果。</summary>
public sealed class DpsSnapshot
{
    /// <summary>集計の開始時刻 (ミリ秒)。</summary>
    public long StartMs { get; init; }

    /// <summary>集計の終了時刻 (ミリ秒)。</summary>
    public long EndMs { get; init; }

    /// <summary>集計時間 (秒)。</summary>
    public double DurationSeconds { get; init; }

    /// <summary>合計ダメージ。</summary>
    public long TotalDamage { get; init; }

    /// <summary>うちペットが出したダメージ。</summary>
    public long TotalPetDamage { get; init; }

    /// <summary>1 秒あたりの合計ダメージ。</summary>
    public double TotalDps { get; init; }

    /// <summary>行為者ごとの集計。ダメージの多い順。</summary>
    public IReadOnlyList<ActorDps> Actors { get; init; } = Array.Empty<ActorDps>();
}

/// <summary>
/// ダメージの出来事を行為者ごとに合計する。
/// </summary>
/// <remarks>
/// <para>
/// 行為者は <see cref="ActorIdentity"/> で区別する。バトルログに <c>@ワールド</c> が
/// 付いていれば同名の別人を分けて数え、付いていなければ名前だけで数える。
/// </para>
/// <para>
/// <see cref="Pets"/> に登録されたペットのダメージは、持ち主が分かれば持ち主に
/// 合算し (<see cref="ActorDps.PetDamage"/> に内訳を残す)、分からなければ
/// <see cref="ActorDps.IsPet"/> を立てて別の行為者として残す。
/// <see cref="MergePets"/> を <see langword="false"/> にすると統合しない。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed class DpsAggregator
{
    private const long DuplicateWindowMs = 750;
    private readonly List<DamageSample> _samples = new();
    private readonly Dictionary<DamageFingerprint, long> _lastDamageByFingerprint = new();
    private long _firstMs = long.MaxValue;
    private long _lastMs = long.MinValue;

    /// <summary>ペットと持ち主の対応表。</summary>
    public PetRegistry Pets { get; } = new();

    /// <summary>ペットのダメージを持ち主に合算するか。既定は <see langword="true"/>。</summary>
    public bool MergePets { get; set; } = true;

    /// <summary>取り込んだ出来事の数。</summary>
    public int EventCount { get; private set; }

    /// <summary>取り込んだダメージの数。</summary>
    public int DamageCount { get; private set; }

    /// <summary>行為者が分からなかったダメージの数。</summary>
    public int UnknownSourceCount { get; private set; }

    /// <summary>近接して再送信された同一ダメージとして除外した数。</summary>
    public int DuplicateDamageCount { get; private set; }

    /// <summary>出来事を 1 件取り込む。</summary>
    public void Add(CombatEvent combatEvent)
    {
        ArgumentNullException.ThrowIfNull(combatEvent);
        EventCount++;

        if (combatEvent.Type != CombatEventType.Damage)
        {
            return;
        }

        DamageCount++;
        var fingerprint = new DamageFingerprint(combatEvent);
        if (_lastDamageByFingerprint.TryGetValue(fingerprint, out var previousMs) &&
            Math.Abs(combatEvent.TimestampMs - previousMs) <= DuplicateWindowMs)
        {
            DuplicateDamageCount++;
            return;
        }

        _lastDamageByFingerprint[fingerprint] = combatEvent.TimestampMs;
        if (combatEvent.TimestampMs < _firstMs)
        {
            _firstMs = combatEvent.TimestampMs;
        }

        if (combatEvent.TimestampMs > _lastMs)
        {
            _lastMs = combatEvent.TimestampMs;
        }

        if (string.IsNullOrEmpty(combatEvent.Source))
        {
            UnknownSourceCount++;
            return;
        }

        var actor = ActorIdentity.Parse(combatEvent.Source);
        long petValue = 0;

        if (MergePets && Pets.TryGetOwner(actor, out var owner))
        {
            petValue = combatEvent.Value;
            actor = owner;
        }

        _samples.Add(new DamageSample(combatEvent.TimestampMs, actor, combatEvent.Value, petValue));
    }

    /// <summary>出来事をまとめて取り込む。</summary>
    public void AddRange(IEnumerable<CombatEvent> events)
    {
        ArgumentNullException.ThrowIfNull(events);
        foreach (var combatEvent in events)
        {
            Add(combatEvent);
        }
    }

    /// <summary>最後に取り込んだ時刻までの集計を返す。</summary>
    public DpsSnapshot Snapshot() => Snapshot(_lastMs == long.MinValue ? 0 : _lastMs);

    /// <summary>指定時刻までの集計を返す。</summary>
    public DpsSnapshot Snapshot(long nowMs) => Build(nowMs, long.MinValue);

    /// <summary>指定時刻から遡った範囲の集計を返す。</summary>
    public DpsSnapshot SnapshotWindow(long nowMs, long windowMs)
    {
        if (windowMs <= 0)
        {
            throw new ArgumentOutOfRangeException(nameof(windowMs), windowMs, "windowMs must be positive.");
        }

        return Build(nowMs, nowMs - windowMs);
    }

    /// <summary>集計を初期化する。ペットの登録は残る。</summary>
    public void Reset()
    {
        _samples.Clear();
        _firstMs = long.MaxValue;
        _lastMs = long.MinValue;
        EventCount = 0;
        DamageCount = 0;
        UnknownSourceCount = 0;
        DuplicateDamageCount = 0;
        _lastDamageByFingerprint.Clear();
    }

    private DpsSnapshot Build(long nowMs, long fromMs)
    {
        var totals = new Dictionary<ActorIdentity, Totals>();
        var startMs = long.MaxValue;
        var endMs = long.MinValue;
        long totalDamage = 0;
        long totalPetDamage = 0;

        foreach (var sample in _samples)
        {
            if (sample.TimestampMs > nowMs || sample.TimestampMs < fromMs)
            {
                continue;
            }

            totals.TryGetValue(sample.Actor, out var current);
            current.Damage += sample.Value;
            current.PetDamage += sample.PetValue;
            totals[sample.Actor] = current;

            totalDamage += sample.Value;
            totalPetDamage += sample.PetValue;

            if (sample.TimestampMs < startMs)
            {
                startMs = sample.TimestampMs;
            }

            if (sample.TimestampMs > endMs)
            {
                endMs = sample.TimestampMs;
            }
        }

        if (totals.Count == 0)
        {
            return new DpsSnapshot { StartMs = nowMs, EndMs = nowMs };
        }

        // Snapshot は呼び出し時刻までの経過時間を分母にする。SnapshotWindow と Snapshot() は
        // 最後のサンプル時刻までに限定するため、戦闘終了後の表示は凍結される。
        var durationEndMs = fromMs == long.MinValue && nowMs >= endMs ? nowMs : endMs;

        // OCR は画面上に溜まった複数行を同じフレームで受け取ることがある。
        // 1 ミリ秒で割ると初回だけ数十万〜数百万 DPS になるため、表示上の最小窓を 1 秒にする。
        var durationSeconds = Math.Max((durationEndMs - startMs) / 1000.0, 1.0);

        var actors = new List<ActorDps>(totals.Count);
        foreach (var pair in totals)
        {
            actors.Add(new ActorDps
            {
                Name = pair.Key.Name,
                World = pair.Key.World,
                Damage = pair.Value.Damage,
                PetDamage = pair.Value.PetDamage,
                Dps = pair.Value.Damage / durationSeconds,
                Share = totalDamage == 0 ? 0.0 : (double)pair.Value.Damage / totalDamage,
                IsPet = Pets.IsPet(pair.Key) && !Pets.TryGetOwner(pair.Key, out _),
            });
        }

        actors.Sort(static (left, right) => right.Damage.CompareTo(left.Damage));

        return new DpsSnapshot
        {
            StartMs = startMs,
            EndMs = durationEndMs,
            DurationSeconds = durationSeconds,
            TotalDamage = totalDamage,
            TotalPetDamage = totalPetDamage,
            TotalDps = totalDamage / durationSeconds,
            Actors = actors,
        };
    }

    private struct Totals
    {
        public long Damage;
        public long PetDamage;
    }

    private readonly record struct DamageSample(long TimestampMs, ActorIdentity Actor, long Value, long PetValue);

    private readonly struct DamageFingerprint : IEquatable<DamageFingerprint>
    {
        public DamageFingerprint(CombatEvent combatEvent)
        {
            Source = combatEvent.Source ?? string.Empty;
            Target = combatEvent.Target ?? string.Empty;
            Action = combatEvent.Action ?? string.Empty;
            RawText = combatEvent.RawText;
            Value = combatEvent.Value;
        }

        public string Source { get; }
        public string Target { get; }
        public string Action { get; }
        public string RawText { get; }
        public long Value { get; }

        public bool Equals(DamageFingerprint other) =>
            Value == other.Value &&
            string.Equals(Source, other.Source, StringComparison.Ordinal) &&
            string.Equals(Target, other.Target, StringComparison.Ordinal) &&
            string.Equals(Action, other.Action, StringComparison.Ordinal) &&
            string.Equals(RawText, other.RawText, StringComparison.Ordinal);

        public override bool Equals(object? obj) => obj is DamageFingerprint other && Equals(other);

        public override int GetHashCode() => HashCode.Combine(
            StringComparer.Ordinal.GetHashCode(Source),
            StringComparer.Ordinal.GetHashCode(Target),
            StringComparer.Ordinal.GetHashCode(Action),
            StringComparer.Ordinal.GetHashCode(RawText),
            Value);
    }
}
