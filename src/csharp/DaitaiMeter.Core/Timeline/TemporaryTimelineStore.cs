using System.Collections.Concurrent;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace DaitaiMeter.Core.Timeline;

/// <summary>Reads, writes, and prunes anonymized temporary JSONL timeline sessions.</summary>
public sealed class TemporaryTimelineStore
{
    internal static readonly JsonSerializerOptions JsonOptions = CreateJsonOptions();
    private static readonly ConcurrentDictionary<string, SemaphoreSlim> DirectoryGates =
        new(StringComparer.OrdinalIgnoreCase);
    private readonly int _maxFiles;
    private readonly string _directory;
    private readonly TimeProvider _timeProvider;
    private readonly SemaphoreSlim _directoryGate;

    public TemporaryTimelineStore(
        int maxFiles,
        string? directory = null,
        TimeProvider? timeProvider = null)
    {
        if (maxFiles <= 0) throw new ArgumentOutOfRangeException(nameof(maxFiles), "At least one file must be retained.");
        _maxFiles = maxFiles;
        _directory = Path.GetFullPath(directory ?? TimelinePaths.TemporaryDirectory);
        _directoryGate = DirectoryGates.GetOrAdd(_directory, static _ => new SemaphoreSlim(1, 1));
        _timeProvider = timeProvider ?? TimeProvider.System;
    }

    /// <summary>Creates a session writer. Only already-anonymized events should be appended.</summary>
    public async Task<TemporaryTimelineWriter> CreateSessionAsync(
        Guid? sessionId = null,
        CancellationToken cancellationToken = default)
    {
        Directory.CreateDirectory(_directory);
        var now = _timeProvider.GetUtcNow();
        var metadata = new TimelineSessionMetadata
        {
            SessionId = sessionId ?? Guid.NewGuid(),
            CreatedAtUtc = now,
            StartedAtUtc = now
        };
        return await CreateSessionAsync(metadata, cancellationToken).ConfigureAwait(false);
    }

    /// <summary>Creates a session writer with explicitly supplied metadata.</summary>
    public async Task<TemporaryTimelineWriter> CreateSessionAsync(
        TimelineSessionMetadata metadata,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(metadata);
        ValidateMetadata(metadata);
        await _directoryGate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            Directory.CreateDirectory(_directory);

            var finalPath = SessionPath(metadata);
            var writingPath = finalPath + ".writing";
            if (File.Exists(finalPath) || File.Exists(writingPath))
                throw new IOException($"A temporary timeline session already exists for {metadata.SessionId:D}.");

            var stream = new FileStream(
                writingPath,
                FileMode.CreateNew,
                FileAccess.Write,
                FileShare.None,
                64 * 1024,
                FileOptions.Asynchronous | FileOptions.SequentialScan);
            var writer = new StreamWriter(stream, leaveOpen: false) { AutoFlush = false };
            var transferred = false;
            try
            {
                var line = JsonSerializer.Serialize(new MetadataLine(metadata), JsonOptions);
                await writer.WriteLineAsync(line.AsMemory(), cancellationToken).ConfigureAwait(false);
                await writer.FlushAsync(cancellationToken).ConfigureAwait(false);
                var result = new TemporaryTimelineWriter(writer, writingPath, finalPath, OnCompletedAsync);
                transferred = true;
                return result;
            }
            finally
            {
                if (!transferred)
                {
                    await writer.DisposeAsync().ConfigureAwait(false);
                    File.Delete(writingPath);
                }
            }
        }
        finally
        {
            _directoryGate.Release();
        }
    }

    /// <summary>Reads one completed temporary JSONL session. Format errors are propagated.</summary>
    public async Task<TemporaryTimelineSession> ReadAsync(
        string filePath,
        CancellationToken cancellationToken = default)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(filePath);
        await _directoryGate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            return await ReadCoreAsync(Path.GetFullPath(filePath), cancellationToken).ConfigureAwait(false);
        }
        finally
        {
            _directoryGate.Release();
        }
    }

    /// <summary>Lists completed temporary files, newest creation time first.</summary>
    public async Task<IReadOnlyList<TemporaryTimelineSession>> ListAsync(
        CancellationToken cancellationToken = default)
    {
        var sessions = new List<TemporaryTimelineSession>();
        await _directoryGate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (!Directory.Exists(_directory)) return sessions;

            foreach (var file in EnumerateFiles())
            {
                cancellationToken.ThrowIfCancellationRequested();
                sessions.Add(await ReadCoreAsync(file.FullName, cancellationToken).ConfigureAwait(false));
            }

            sessions.Sort((left, right) =>
                right.Metadata.CreatedAtUtc.CompareTo(left.Metadata.CreatedAtUtc));
            return sessions;
        }
        finally
        {
            _directoryGate.Release();
        }
    }

    /// <summary>Deletes completed temporary files not among the newest configured maximum.</summary>
    public async Task PruneAsync(CancellationToken cancellationToken = default)
    {
        await _directoryGate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (!Directory.Exists(_directory)) return;

            foreach (var file in EnumerateFiles().Skip(_maxFiles))
            {
                cancellationToken.ThrowIfCancellationRequested();
                file.Delete();
            }
        }
        finally
        {
            _directoryGate.Release();
        }
    }

    public string GetSessionPath(Guid sessionId)
    {
        var suffix = $"-{sessionId:N}.jsonl";
        var path = Directory.Exists(_directory)
            ? Directory.EnumerateFiles(_directory, "*.jsonl", SearchOption.TopDirectoryOnly)
                .FirstOrDefault(file => file.EndsWith(suffix, StringComparison.OrdinalIgnoreCase))
            : null;
        return path ?? Path.Combine(_directory, suffix.TrimStart('-'));
    }

    private async Task<TemporaryTimelineSession> ReadCoreAsync(
        string fullPath,
        CancellationToken cancellationToken)
    {
        TimelineSessionMetadata? metadata = null;
        var events = new List<TimelineEvent>();

        await using var stream = new FileStream(
            fullPath, FileMode.Open, FileAccess.Read, FileShare.Read, 64 * 1024,
            FileOptions.Asynchronous | FileOptions.SequentialScan);
        using var reader = new StreamReader(stream);
        var lineNumber = 0;
        while (await reader.ReadLineAsync(cancellationToken).ConfigureAwait(false) is { } line)
        {
            lineNumber++;
            if (line.Length == 0) continue;
            var kind = ReadRecordType(line, fullPath, lineNumber);
            switch (kind)
            {
                case "metadata":
                    if (lineNumber != 1 || metadata is not null)
                        throw InvalidLine(fullPath, lineNumber, "Metadata must be the first and only metadata record.");
                    var metadataLine = JsonSerializer.Deserialize<MetadataLine>(line, JsonOptions)
                        ?? throw InvalidLine(fullPath, lineNumber, "Metadata is null.");
                    ValidateMetadata(metadataLine.Metadata);
                    metadata = metadataLine.Metadata;
                    break;
                case "event":
                    if (metadata is null)
                        throw InvalidLine(fullPath, lineNumber, "An event appeared before metadata.");
                    var eventLine = JsonSerializer.Deserialize<EventLine>(line, JsonOptions)
                        ?? throw InvalidLine(fullPath, lineNumber, "Event is null.");
                    ValidateEvent(eventLine.Event);
                    events.Add(eventLine.Event);
                    break;
                default:
                    throw InvalidLine(fullPath, lineNumber, $"Unknown record type '{kind}'.");
            }
        }

        if (metadata is null) throw new JsonException($"'{fullPath}' has no metadata record.");
        return new TemporaryTimelineSession(metadata, SanitizeLegacyEvents(events), fullPath);
    }

    private static IReadOnlyList<TimelineEvent> SanitizeLegacyEvents(List<TimelineEvent> events)
    {
        var anonymizer = new TimelineAnonymizer();
        var largestAllyId = events
            .SelectMany(item => new[] { item.Source, item.Target })
            .Select(name => TryGetAnonymousId(name, "Ally "))
            .DefaultIfEmpty()
            .Max();
        for (var index = 1; index <= largestAllyId; index++)
        {
            anonymizer.RegisterAlly($"__legacy_ally_{index}");
        }

        var sanitized = new List<TimelineEvent>(events.Count);
        foreach (var timelineEvent in events)
        {
            var source = SanitizeLegacyName(timelineEvent.Source, anonymizer);
            var target = SanitizeLegacyName(timelineEvent.Target, anonymizer);
            var primaryName = timelineEvent.Kind is TimelineEventKind.BuffGain or TimelineEventKind.BuffFade or TimelineEventKind.Heal
                ? timelineEvent.Target
                : timelineEvent.Source;
            var lane = DpsDamagePolicy.LooksLikePlayerName(primaryName ?? string.Empty)
                ? TimelineLane.Ally
                : timelineEvent.Lane;
            sanitized.Add(timelineEvent with { Source = source, Target = target, Lane = lane });
        }
        return sanitized;
    }

    private static string? SanitizeLegacyName(string? name, TimelineAnonymizer anonymizer)
    {
        if (string.IsNullOrWhiteSpace(name) || !DpsDamagePolicy.LooksLikePlayerName(name) ||
            name.StartsWith("Ally ", StringComparison.Ordinal))
        {
            return name;
        }

        anonymizer.RegisterAlly(name);
        return anonymizer.Classify(name, TimelineLane.Ally).Name;
    }

    private static int TryGetAnonymousId(string? name, string prefix)
    {
        if (string.IsNullOrEmpty(name) || !name.StartsWith(prefix, StringComparison.Ordinal) ||
            !int.TryParse(name[prefix.Length..], out var value))
        {
            return 0;
        }
        return Math.Max(0, value);
    }

    private string SessionPath(TimelineSessionMetadata metadata) => Path.Combine(
        _directory,
        $"{metadata.CreatedAtUtc.ToLocalTime():yyyyMMdd-HHmmss-fff}-{metadata.SessionId:N}.jsonl");

    private IEnumerable<FileInfo> EnumerateFiles() => new DirectoryInfo(_directory)
        .EnumerateFiles("*.jsonl", SearchOption.TopDirectoryOnly)
        .OrderByDescending(static file => file.CreationTimeUtc)
        .ThenByDescending(static file => file.Name, StringComparer.Ordinal);

    private async Task OnCompletedAsync(CancellationToken cancellationToken)
    {
        await PruneAsync(cancellationToken).ConfigureAwait(false);
    }

    private static void ValidateMetadata(TimelineSessionMetadata metadata)
    {
        if (metadata.SessionId == Guid.Empty) throw new ArgumentException("Session ID cannot be empty.", nameof(metadata));
        if (metadata.FormatVersion != TimelineSessionMetadata.CurrentFormatVersion)
            throw new NotSupportedException($"Timeline JSONL format version {metadata.FormatVersion} is not supported.");
    }

    private static void ValidateEvent(TimelineEvent timelineEvent)
    {
        if (timelineEvent is null) throw new ArgumentNullException(nameof(timelineEvent));
        if (timelineEvent.EventId == Guid.Empty) throw new JsonException("Timeline event ID cannot be empty.");
        if (timelineEvent.Timestamp < TimeSpan.Zero) throw new JsonException("Timeline event timestamp cannot be negative.");
        if (timelineEvent.Pairing is { } pairing && pairing.End < pairing.Start)
            throw new JsonException("Timeline pairing end precedes its start.");
    }

    private static string ReadRecordType(string line, string path, int lineNumber)
    {
        using var document = JsonDocument.Parse(line);
        if (!document.RootElement.TryGetProperty("recordType", out var value) || value.ValueKind != JsonValueKind.String)
            throw InvalidLine(path, lineNumber, "Missing recordType.");
        return value.GetString()!;
    }

    private static JsonException InvalidLine(string path, int lineNumber, string message) =>
        new($"Invalid temporary timeline '{path}', line {lineNumber}: {message}");

    private static JsonSerializerOptions CreateJsonOptions() => new(JsonSerializerDefaults.Web)
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = false,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        Converters = { new JsonStringEnumConverter(JsonNamingPolicy.CamelCase) }
    };

    internal sealed record MetadataLine(TimelineSessionMetadata Metadata)
    {
        public string RecordType => "metadata";
    }

    internal sealed record EventLine(TimelineEvent Event)
    {
        public string RecordType => "event";
    }
}

/// <summary>A single-use, thread-safe writer for an anonymized temporary timeline session.</summary>
public sealed class TemporaryTimelineWriter : IAsyncDisposable
{
    private readonly StreamWriter _writer;
    private readonly SemaphoreSlim _gate = new(1, 1);
    private readonly string _writingPath;
    private readonly string _finalPath;
    private readonly Func<CancellationToken, Task> _completed;
    private bool _closed;

    internal TemporaryTimelineWriter(
        StreamWriter writer,
        string writingPath,
        string finalPath,
        Func<CancellationToken, Task> completed)
    {
        _writer = writer;
        _writingPath = writingPath;
        _finalPath = finalPath;
        _completed = completed;
    }

    /// <summary>Appends one anonymized event and flushes it to disk.</summary>
    public async Task AppendAsync(TimelineEvent timelineEvent, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(timelineEvent);
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            ThrowIfClosed();
            if (timelineEvent.EventId == Guid.Empty || timelineEvent.Timestamp < TimeSpan.Zero)
                throw new ArgumentException("Invalid timeline event.", nameof(timelineEvent));
            var line = JsonSerializer.Serialize(new TemporaryTimelineStore.EventLine(timelineEvent), TemporaryTimelineStore.JsonOptions);
            await _writer.WriteLineAsync(line.AsMemory(), cancellationToken).ConfigureAwait(false);
            await _writer.FlushAsync(cancellationToken).ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
        }
    }

    /// <summary>Atomically publishes the completed <c>.jsonl</c> file, then applies retention.</summary>
    public async Task CompleteAsync(CancellationToken cancellationToken = default)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            ThrowIfClosed();
            await _writer.FlushAsync(cancellationToken).ConfigureAwait(false);
            await _writer.DisposeAsync().ConfigureAwait(false);
            File.Move(_writingPath, _finalPath);
            _closed = true;
        }
        finally
        {
            _gate.Release();
        }

        await _completed(cancellationToken).ConfigureAwait(false);
    }

    /// <summary>Closes the writer and removes its unpublished file.</summary>
    public async Task AbortAsync(CancellationToken cancellationToken = default)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (!_closed)
            {
                await _writer.DisposeAsync().ConfigureAwait(false);
                File.Delete(_writingPath);
                _closed = true;
            }
        }
        finally
        {
            _gate.Release();
        }
    }

    public async ValueTask DisposeAsync()
    {
        await _gate.WaitAsync().ConfigureAwait(false);
        try
        {
            if (!_closed)
            {
                await _writer.DisposeAsync().ConfigureAwait(false);
                _closed = true;
            }
        }
        finally
        {
            _gate.Release();
            _gate.Dispose();
        }
    }

    private void ThrowIfClosed()
    {
        if (_closed) throw new InvalidOperationException("The temporary timeline writer is closed.");
    }
}
