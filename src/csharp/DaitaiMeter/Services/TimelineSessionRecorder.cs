using DaitaiMeter.Core;
using DaitaiMeter.Core.Timeline;
using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Services;

/// <summary>解析済みイベントを匿名化し、一時タイムラインへ追記する。</summary>
internal sealed class TimelineSessionRecorder : IAsyncDisposable
{
    private static readonly TimeSpan PairingLifetime = TimeSpan.FromMinutes(1);

    private readonly TemporaryTimelineWriter _writer;
    private readonly TimelineAnonymizer _anonymizer = new();
    private readonly long _originMs;
    private readonly string? _localPlayerName;
    private readonly List<PendingEvent> _preparations = new();
    private readonly List<PendingEvent> _casts = new();
    private readonly List<PendingEvent> _effects = new();
    private string? _failureMessage;

    /// <summary>保存を停止した理由。継続できていれば <see langword="null"/>。</summary>
    public string? FailureMessage => _failureMessage;

    private TimelineSessionRecorder(
        TemporaryTimelineWriter writer,
        long originMs,
        string? localPlayerName)
    {
        _writer = writer;
        _originMs = originMs;
        _localPlayerName = localPlayerName;
        if (!string.IsNullOrWhiteSpace(localPlayerName))
        {
            _anonymizer.RegisterAlly(localPlayerName);
        }
    }

    /// <summary>設定に応じてレコーダーを作る。保存OFFならnullを返す。</summary>
    public static async Task<TimelineSessionRecorder?> CreateAsync(
        AppSettings settings,
        long originMs,
        CancellationToken cancellationToken)
    {
        if (!settings.SaveTimelineLogs)
        {
            return null;
        }

        var store = new TemporaryTimelineStore(settings.TimelineTemporarySessionCount);
        var now = DateTimeOffset.UtcNow;
        var metadata = new TimelineSessionMetadata
        {
            CreatedAtUtc = now,
            StartedAtUtc = now,
        };
        var writer = await store.CreateSessionAsync(metadata, cancellationToken).ConfigureAwait(false);
        return new TimelineSessionRecorder(writer, originMs, settings.DisplayName);
    }

    /// <summary>1件の解析済みイベントを匿名化して追記する。</summary>
    public async Task AppendAsync(CombatEvent combatEvent, CancellationToken cancellationToken)
    {
        if (_failureMessage is not null)
        {
            return;
        }

        try
        {
            var timestamp = TimeSpan.FromMilliseconds(Math.Max(0, combatEvent.TimestampMs - _originMs));
            var source = Classify(combatEvent.Source, SourceLane(combatEvent));
            var target = Classify(combatEvent.Target, TargetLane(combatEvent));
            var lane = combatEvent.Type is CombatEventType.BuffGain or CombatEventType.BuffFade or CombatEventType.Heal
                ? target.Lane
                : source.Lane;

            var pairing = TakePairing(combatEvent, source, target, timestamp);
            var timelineEvent = new TimelineEvent
            {
                Kind = MapKind(combatEvent.Type),
                Lane = lane,
                EffectCategory = MapEffectCategory(combatEvent),
                Source = source.Name,
                Target = target.Name,
                Action = combatEvent.Action,
                Value = combatEvent.Value == 0 ? null : combatEvent.Value,
                Timestamp = timestamp,
                Uncertain = combatEvent.Uncertain,
                Pairing = pairing,
            };

            TrackStart(combatEvent, timelineEvent, source, target);
            await _writer.AppendAsync(timelineEvent, cancellationToken).ConfigureAwait(false);
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidOperationException or
            ArgumentException or NotSupportedException or System.Text.Json.JsonException)
        {
            _failureMessage = exception.Message;
        }
    }

    public async Task CompleteAsync(CancellationToken cancellationToken = default)
    {
        if (_failureMessage is not null)
        {
            await _writer.AbortAsync(cancellationToken).ConfigureAwait(false);
            return;
        }

        await _writer.CompleteAsync(cancellationToken).ConfigureAwait(false);
    }

    public async Task AbortAsync(CancellationToken cancellationToken = default) =>
        await _writer.AbortAsync(cancellationToken).ConfigureAwait(false);

    public async ValueTask DisposeAsync() => await _writer.DisposeAsync();

    private TimelineActorName Classify(string? name, TimelineLane desiredLane)
    {
        if (string.IsNullOrWhiteSpace(name))
        {
            return new TimelineActorName(null, desiredLane);
        }

        if (desiredLane == TimelineLane.Ally)
        {
            _anonymizer.RegisterAlly(name);
        }
        else if (desiredLane == TimelineLane.Enemy)
        {
            _anonymizer.RegisterEnemy(name);
        }

        return _anonymizer.Classify(name, desiredLane);
    }

    private TimelineLane SourceLane(CombatEvent combatEvent)
    {
        if (combatEvent.Type == CombatEventType.Damage)
        {
            if (LooksLikeAlly(combatEvent.Source))
            {
                return TimelineLane.Ally;
            }

            return LooksLikeAlly(combatEvent.Target) ? TimelineLane.Enemy : TimelineLane.Unknown;
        }

        if (LooksLikeAlly(combatEvent.Source))
        {
            return TimelineLane.Ally;
        }

        if (combatEvent.Type is CombatEventType.Preparation or CombatEventType.Cast or CombatEventType.CastInterrupted)
        {
            return TimelineLane.Enemy;
        }

        return TimelineLane.Unknown;
    }

    private TimelineLane TargetLane(CombatEvent combatEvent)
    {
        if (combatEvent.Type == CombatEventType.Damage)
        {
            if (LooksLikeAlly(combatEvent.Target))
            {
                return TimelineLane.Ally;
            }

            return LooksLikeAlly(combatEvent.Source) ? TimelineLane.Enemy : TimelineLane.Unknown;
        }

        if (LooksLikeAlly(combatEvent.Target))
        {
            return TimelineLane.Ally;
        }

        if (combatEvent.Type is CombatEventType.BuffGain or CombatEventType.BuffFade &&
            combatEvent.RawText.Contains("[DEBUFF]", StringComparison.Ordinal))
        {
            return TimelineLane.Enemy;
        }

        return TimelineLane.Unknown;
    }

    private static bool LooksLikeAlly(string? name) =>
        !string.IsNullOrWhiteSpace(name) &&
        (DpsDamagePolicy.LooksLikePlayerName(name) || PetRegistry.IsDefaultPet(name));

    private TimelinePairingSpan? TakePairing(
        CombatEvent combatEvent,
        TimelineActorName source,
        TimelineActorName target,
        TimeSpan timestamp)
    {
        IEnumerable<PendingEvent>? candidates = combatEvent.Type switch
        {
            CombatEventType.Damage or CombatEventType.CastInterrupted => _preparations.Concat(_casts),
            CombatEventType.BuffFade => _effects,
            _ => null,
        };
        if (candidates is null)
        {
            return null;
        }

        var actor = combatEvent.Type == CombatEventType.BuffFade ? target.Name : source.Name;
        var pending = candidates
            .Where(item =>
                item.Actor == actor &&
                item.Action == combatEvent.Action &&
                timestamp >= item.Timestamp &&
                timestamp - item.Timestamp <= PairingLifetime)
            .OrderByDescending(item => item.Timestamp)
            .FirstOrDefault();
        if (pending is null)
        {
            return null;
        }

        var span = new TimelinePairingSpan(pending.Timestamp, timestamp, pending.EventId);
        RemovePending(pending);
        return span;
    }

    private void TrackStart(
        CombatEvent combatEvent,
        TimelineEvent timelineEvent,
        TimelineActorName source,
        TimelineActorName target)
    {
        switch (combatEvent.Type)
        {
            case CombatEventType.Preparation:
                _preparations.Add(new PendingEvent(timelineEvent.EventId, source.Name, timelineEvent.Action, timelineEvent.Timestamp));
                break;
            case CombatEventType.Cast:
                _casts.Add(new PendingEvent(timelineEvent.EventId, source.Name, timelineEvent.Action, timelineEvent.Timestamp));
                break;
            case CombatEventType.BuffGain:
                _effects.Add(new PendingEvent(timelineEvent.EventId, target.Name, timelineEvent.Action, timelineEvent.Timestamp));
                break;
        }

        PruneExpired(timelineEvent.Timestamp);
    }

    private void RemovePending(PendingEvent pending)
    {
        _preparations.Remove(pending);
        _casts.Remove(pending);
        _effects.Remove(pending);
    }

    private void PruneExpired(TimeSpan now)
    {
        _preparations.RemoveAll(item => now - item.Timestamp > PairingLifetime);
        _casts.RemoveAll(item => now - item.Timestamp > PairingLifetime);
        _effects.RemoveAll(item => now - item.Timestamp > PairingLifetime);
    }

    private static TimelineEffectCategory MapEffectCategory(CombatEvent combatEvent)
    {
        if (combatEvent.Type is not CombatEventType.BuffGain and not CombatEventType.BuffFade)
        {
            return TimelineEffectCategory.Unknown;
        }

        if (combatEvent.RawText.Contains("[DEBUFF]", StringComparison.Ordinal))
        {
            return TimelineEffectCategory.Debuff;
        }

        return combatEvent.RawText.Contains("[BUFF]", StringComparison.Ordinal)
            ? TimelineEffectCategory.Buff
            : TimelineEffectCategory.Unknown;
    }

    private static TimelineEventKind MapKind(CombatEventType type) => type switch
    {
        CombatEventType.Damage => TimelineEventKind.Damage,
        CombatEventType.Heal => TimelineEventKind.Heal,
        CombatEventType.BuffGain => TimelineEventKind.BuffGain,
        CombatEventType.BuffFade => TimelineEventKind.BuffFade,
        CombatEventType.Cast => TimelineEventKind.Cast,
        CombatEventType.CastInterrupted => TimelineEventKind.CastInterrupted,
        CombatEventType.Preparation => TimelineEventKind.Preparation,
        CombatEventType.Enmity => TimelineEventKind.Enmity,
        _ => TimelineEventKind.Unknown,
    };

    private sealed record PendingEvent(Guid EventId, string? Actor, string? Action, TimeSpan Timestamp);
}
