using System.Text.Json.Serialization;

namespace DaitaiMeter.Core.Timeline;

/// <summary>The type of an event in a capture timeline.</summary>
[JsonConverter(typeof(JsonStringEnumConverter))]
public enum TimelineEventKind
{
    Damage,
    Heal,
    BuffGain,
    BuffFade,
    Preparation,
    Cast,
    CastInterrupted,
    Enmity,
    Unknown
}

/// <summary>The side on which an event actor is located.</summary>
[JsonConverter(typeof(JsonStringEnumConverter))]
public enum TimelineLane
{
    Ally,
    Enemy,
    Unknown
}

/// <summary>The positive or negative category of a status effect.</summary>
[JsonConverter(typeof(JsonStringEnumConverter))]
public enum TimelineEffectCategory
{
    Unknown,
    Buff,
    Debuff
}

/// <summary>Metadata stored as the first JSONL record in a temporary session.</summary>
public sealed record TimelineSessionMetadata
{
    public const int CurrentFormatVersion = 1;

    public Guid SessionId { get; init; } = Guid.NewGuid();
    public int FormatVersion { get; init; } = CurrentFormatVersion;
    public DateTimeOffset CreatedAtUtc { get; init; }
    public DateTimeOffset StartedAtUtc { get; init; }
}

/// <summary>An optional link between this event and another position in the timeline.</summary>
public sealed record TimelinePairingSpan(
    TimeSpan Start,
    TimeSpan End,
    Guid? PairedEventId = null)
{
    public TimeSpan Duration => End - Start;
}

/// <summary>
/// A timeline event. <see cref="Timestamp"/> is relative to the beginning of the session.
/// </summary>
public sealed record TimelineEvent
{
    public Guid EventId { get; init; } = Guid.NewGuid();
    public TimelineEventKind Kind { get; init; } = TimelineEventKind.Unknown;
    public TimelineLane Lane { get; init; } = TimelineLane.Unknown;
    public TimelineEffectCategory EffectCategory { get; init; } = TimelineEffectCategory.Unknown;
    public string? Source { get; init; }
    public string? Target { get; init; }
    public string? Action { get; init; }
    public double? Value { get; init; }
    public TimeSpan Timestamp { get; init; }
    public bool Uncertain { get; init; }
    public TimelinePairingSpan? Pairing { get; init; }
}

/// <summary>A temporary JSONL session parsed for import or inspection.</summary>
public sealed record TemporaryTimelineSession(
    TimelineSessionMetadata Metadata,
    IReadOnlyList<TimelineEvent> Events,
    string FilePath);

/// <summary>A summary returned when listing persistent timeline sessions.</summary>
public sealed record PersistentTimelineSession
{
    public required Guid SessionId { get; init; }
    public required DateTimeOffset CreatedAtUtc { get; init; }
    public required DateTimeOffset StartedAtUtc { get; init; }
    public required DateTimeOffset ImportedAtUtc { get; init; }
    public string? DisplayName { get; init; }
    public required int EventCount { get; init; }
}

/// <summary>A persistent timeline session and all of its events.</summary>
public sealed record PersistentTimelineSessionData(
    PersistentTimelineSession Session,
    IReadOnlyList<TimelineEvent> Events);
