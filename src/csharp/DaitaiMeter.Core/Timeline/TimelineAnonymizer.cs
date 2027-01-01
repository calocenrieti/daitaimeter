namespace DaitaiMeter.Core.Timeline;

/// <summary>The classified and, where appropriate, anonymized representation of an actor name.</summary>
public sealed record TimelineActorName(string? Name, TimelineLane Lane);

/// <summary>
/// Classifies names supplied by the caller and assigns stable session-local IDs to known allies.
/// Enemy and unclassified names are preserved. Original ally names remain in memory only.
/// </summary>
public sealed class TimelineAnonymizer
{
    private readonly object _gate = new();
    private readonly Dictionary<string, TimelineLane> _classifications = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, string> _allyIds = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, string> _unknownIds = new(StringComparer.OrdinalIgnoreCase);

    /// <summary>Creates an empty anonymizer for one timeline session.</summary>
    public TimelineAnonymizer()
    {
    }

    /// <summary>Creates an anonymizer with caller-provided classifications.</summary>
    public TimelineAnonymizer(
        IEnumerable<string> allyNames,
        IEnumerable<string>? enemyNames = null,
        IEnumerable<string>? unknownNames = null)
    {
        foreach (var name in allyNames) RegisterAlly(name);
        if (enemyNames is not null) foreach (var name in enemyNames) RegisterEnemy(name);
        if (unknownNames is not null) foreach (var name in unknownNames) RegisterUnknown(name);
    }

    /// <summary>Registers a known ally and returns its stable session-local ID.</summary>
    public string RegisterAlly(string name)
    {
        var key = ValidateName(name);
        lock (_gate)
        {
            if (_allyIds.TryGetValue(key, out var existing)) return existing;

            if (_classifications.TryGetValue(key, out var lane) && lane == TimelineLane.Ally &&
                _allyIds.TryGetValue(key, out var allyId))
            {
                return allyId;
            }

            _unknownIds.Remove(key);
            var id = $"Ally {_allyIds.Count + 1}";
            _classifications[key] = TimelineLane.Ally;
            _allyIds.Add(key, id);
            return id;
        }
    }

    /// <summary>Registers a known enemy; its name is not rewritten.</summary>
    public void RegisterEnemy(string name) => Register(name, TimelineLane.Enemy);

    /// <summary>Registers a known unclassified actor using an anonymous session-local ID.</summary>
    public void RegisterUnknown(string name)
    {
        var key = ValidateName(name);
        lock (_gate)
        {
            if (_classifications.TryGetValue(key, out _))
            {
                return;
            }

            _classifications.Add(key, TimelineLane.Unknown);
            _unknownIds.Add(key, $"Unknown {_allyIds.Count + _unknownIds.Count + 1}");
        }
    }

    /// <summary>
    /// Classifies a supplied name. Known allies become <c>Ally N</c>; enemy and unknown names remain.
    /// A non-registered name uses <paramref name="unclassifiedLane"/> and is unchanged.
    /// </summary>
    public TimelineActorName Classify(string? name, TimelineLane unclassifiedLane = TimelineLane.Unknown)
    {
        if (string.IsNullOrWhiteSpace(name)) return new TimelineActorName(null, unclassifiedLane);

        var key = name.Trim();
        lock (_gate)
        {
            if (_classifications.TryGetValue(key, out var lane))
            {
                if (lane == TimelineLane.Ally && _allyIds.TryGetValue(key, out var allyId))
                    return new TimelineActorName(allyId, lane);
                if (lane == TimelineLane.Unknown && _unknownIds.TryGetValue(key, out var unknownId))
                    return new TimelineActorName(unknownId, lane);
                return new TimelineActorName(key, lane);
            }

            if (unclassifiedLane == TimelineLane.Enemy)
            {
                _classifications.Add(key, TimelineLane.Enemy);
                return new TimelineActorName(key, TimelineLane.Enemy);
            }

            var id = $"{(unclassifiedLane == TimelineLane.Ally ? "Ally" : "Unknown")} {_allyIds.Count + _unknownIds.Count + 1}";
            _classifications[key] = unclassifiedLane;
            if (unclassifiedLane == TimelineLane.Ally)
                _allyIds.Add(key, id);
            else
                _unknownIds.Add(key, id);
            return new TimelineActorName(id, unclassifiedLane);
        }
    }

    /// <summary>Copies an event after classifying its source and target independently.</summary>
    public TimelineEvent Anonymize(TimelineEvent timelineEvent, TimelineLane unclassifiedLane = TimelineLane.Unknown)
    {
        ArgumentNullException.ThrowIfNull(timelineEvent);
        var source = Classify(timelineEvent.Source, unclassifiedLane);
        var target = Classify(timelineEvent.Target, unclassifiedLane);
        return timelineEvent with { Source = source.Name, Target = target.Name };
    }

    private void Register(string name, TimelineLane lane)
    {
        var key = ValidateName(name);
        lock (_gate)
        {
            if (_classifications.TryGetValue(key, out var existing))
            {
                if (existing == lane || existing == TimelineLane.Ally)
                {
                    return;
                }
                if (existing == TimelineLane.Unknown)
                {
                    _unknownIds.Remove(key);
                    _classifications[key] = lane;
                }
                return;
            }

            _classifications.Add(key, lane);
        }
    }

    private static string ValidateName(string name)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        return name.Trim();
    }
}
