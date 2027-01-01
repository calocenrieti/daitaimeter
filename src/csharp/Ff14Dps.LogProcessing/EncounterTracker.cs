namespace Ff14Dps.LogProcessing;

/// <summary>戦闘の開始とみなす出来事。</summary>
[Flags]
public enum EncounterTrigger
{
    /// <summary>何も開始しない。</summary>
    None = 0,

    /// <summary>ダメージ。</summary>
    Damage = 1,

    /// <summary>回復。</summary>
    Heal = 2,

    /// <summary>アクションの宣言 (詠唱など)。</summary>
    Cast = 4,

    /// <summary>敵視の上昇。</summary>
    Enmity = 8,

    /// <summary>バフまたはデバフの付与。</summary>
    BuffGain = 16,

    /// <summary>既定。ダメージ・回復・敵視・効果付与で開始する。</summary>
    Default = Damage | Heal | Enmity | BuffGain,
}

/// <summary>
/// 出来事の流れから戦闘の開始と終了を判定する。
/// </summary>
/// <remarks>
/// <para>
/// 開始は <see cref="Triggers"/> に該当する出来事が来たとき。終了は
/// <see cref="IdleTimeoutMs"/> のあいだ何も起きなかったときで、判定には
/// <see cref="Update"/> を呼ぶ必要がある (時間は外から与える)。
/// </para>
/// <para>
/// 戦闘が続いているあいだは、どんな出来事でも「最後の出来事」を更新する。
/// 開始の条件だけを <see cref="Triggers"/> で絞っている。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed class EncounterTracker
{
    /// <summary>既定の終了判定 (90 秒)。</summary>
    public const long DefaultIdleTimeoutMs = 90_000;

    private readonly DpsAggregator _aggregator = new();
    private readonly List<Encounter> _completed = new();
    private long _nextId = 1;
    private long _startMs;
    private long _lastEventMs;
    private bool _active;

    /// <summary>既定の設定で作る。</summary>
    public EncounterTracker()
        : this(DefaultIdleTimeoutMs, EncounterTrigger.Default)
    {
    }

    /// <summary>設定を指定して作る。</summary>
    /// <param name="idleTimeoutMs">この時間だけ出来事が無ければ戦闘終了とみなす。</param>
    /// <param name="triggers">戦闘の開始とみなす出来事。</param>
    public EncounterTracker(long idleTimeoutMs, EncounterTrigger triggers = EncounterTrigger.Default)
    {
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(idleTimeoutMs);
        IdleTimeoutMs = idleTimeoutMs;
        Triggers = triggers;
    }

    /// <summary>終了とみなすまでの無通信時間 (ミリ秒)。</summary>
    public long IdleTimeoutMs { get; }

    /// <summary>戦闘の開始とみなす出来事。</summary>
    public EncounterTrigger Triggers { get; }

    /// <summary>現在の戦闘の集計。戦闘が終わっても内容は次の開始まで残る。</summary>
    public DpsAggregator Aggregator => _aggregator;

    /// <summary>ペットと持ち主の対応表。<see cref="Aggregator"/> と共有している。</summary>
    public PetRegistry Pets => _aggregator.Pets;

    /// <summary>戦闘中か。</summary>
    public bool InCombat => _active;

    /// <summary>終了した戦闘。古い順。</summary>
    public IReadOnlyList<Encounter> Completed => _completed;

    /// <summary>戦闘が始まったときに呼ばれる。</summary>
    public event EventHandler<Encounter>? EncounterStarted;

    /// <summary>戦闘が終わったときに呼ばれる。</summary>
    public event EventHandler<Encounter>? EncounterEnded;

    /// <summary>進行中の戦闘。戦闘中でなければ <see langword="null"/>。</summary>
    public Encounter? Current => _active ? Build(_nextId, _startMs, _lastEventMs, isActive: true) : null;

    /// <summary>出来事を 1 件取り込む。</summary>
    /// <returns>この呼び出しで終了した戦闘。無ければ <see langword="null"/>。</returns>
    public Encounter? Add(CombatEvent combatEvent)
    {
        ArgumentNullException.ThrowIfNull(combatEvent);
        var nowMs = combatEvent.TimestampMs;
        Encounter? ended = null;

        if (_active && nowMs - _lastEventMs > IdleTimeoutMs)
        {
            // 次の出来事が来るまでに無通信時間を超えていたら、前の戦闘は終わっている。
            ended = End();
        }

        if (!_active)
        {
            if (!ShouldStart(combatEvent))
            {
                return ended;
            }

            Start(nowMs);
        }

        _aggregator.Add(combatEvent);
        if (nowMs > _lastEventMs)
        {
            _lastEventMs = nowMs;
        }

        return ended;
    }

    /// <summary>出来事をまとめて取り込む。</summary>
    /// <returns>この呼び出しで終了した戦闘。複数終わることもある。</returns>
    public IReadOnlyList<Encounter> AddRange(IEnumerable<CombatEvent> events)
    {
        ArgumentNullException.ThrowIfNull(events);

        List<Encounter>? ended = null;
        foreach (var combatEvent in events)
        {
            if (Add(combatEvent) is { } encounter)
            {
                (ended ??= new List<Encounter>()).Add(encounter);
            }
        }

        return ended ?? (IReadOnlyList<Encounter>)Array.Empty<Encounter>();
    }

    /// <summary>時間を進め、終了条件を満たしていれば戦闘を閉じる。</summary>
    /// <returns>この呼び出しで終了した戦闘。無ければ <see langword="null"/>。</returns>
    public Encounter? Update(long nowMs)
    {
        if (!_active || nowMs - _lastEventMs <= IdleTimeoutMs)
        {
            return null;
        }

        return End();
    }

    /// <summary>戦闘中なら、無通信時間を待たずに閉じる。</summary>
    /// <returns>閉じた戦闘。戦闘中でなければ <see langword="null"/>。</returns>
    public Encounter? Finish() => _active ? End() : null;

    /// <summary>進行中の戦闘を捨てて、記録も消す。</summary>
    public void Reset()
    {
        _aggregator.Reset();
        _completed.Clear();
        _active = false;
        _startMs = 0;
        _lastEventMs = 0;
        _nextId = 1;
    }

    private bool ShouldStart(CombatEvent combatEvent) => combatEvent.Type switch
    {
        CombatEventType.Damage => Triggers.HasFlag(EncounterTrigger.Damage),
        CombatEventType.Heal => Triggers.HasFlag(EncounterTrigger.Heal),
        CombatEventType.Cast => Triggers.HasFlag(EncounterTrigger.Cast),
        CombatEventType.Enmity => Triggers.HasFlag(EncounterTrigger.Enmity),
        CombatEventType.BuffGain => Triggers.HasFlag(EncounterTrigger.BuffGain),
        _ => false,
    };

    private void Start(long nowMs)
    {
        _aggregator.Reset();
        _startMs = nowMs;
        _lastEventMs = nowMs;
        _active = true;
        EncounterStarted?.Invoke(this, Build(_nextId, _startMs, _lastEventMs, isActive: true));
    }

    private Encounter End()
    {
        var encounter = Build(_nextId, _startMs, _lastEventMs, isActive: false);
        _active = false;
        _nextId++;
        _completed.Add(encounter);
        EncounterEnded?.Invoke(this, encounter);
        return encounter;
    }

    private Encounter Build(long id, long startMs, long endMs, bool isActive) => new()
    {
        Id = id,
        StartMs = startMs,
        EndMs = endMs,
        IsActive = isActive,
        Snapshot = _aggregator.Snapshot(endMs),
        EventCount = _aggregator.EventCount,
        DamageCount = _aggregator.DamageCount,
    };
}
