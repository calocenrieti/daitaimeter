using Microsoft.Data.Sqlite;
using System.Collections.Concurrent;
using System.Globalization;

namespace DaitaiMeter.Core.Timeline;

/// <summary>Persistent SQLite storage for imported timeline sessions.</summary>
public sealed class PersistentTimelineStore
{
    public const int CurrentSchemaVersion = 2;
    private static readonly ConcurrentDictionary<string, SemaphoreSlim> DatabaseGates =
        new(StringComparer.OrdinalIgnoreCase);

    private readonly string _databasePath;
    private readonly string _connectionString;
    private readonly SemaphoreSlim _gate;
    private readonly TemporaryTimelineStore _temporaryStore;
    private readonly TimeProvider _timeProvider;

    public PersistentTimelineStore(
        string? databasePath = null,
        TimeProvider? timeProvider = null,
        string? temporaryDirectory = null)
    {
        _databasePath = Path.GetFullPath(databasePath ?? TimelinePaths.DatabasePath);
        _connectionString = new SqliteConnectionStringBuilder
        {
            DataSource = _databasePath,
            Mode = SqliteOpenMode.ReadWriteCreate,
            Cache = SqliteCacheMode.Shared,
            ForeignKeys = true
        }.ToString();
        _gate = DatabaseGates.GetOrAdd(_databasePath, static _ => new SemaphoreSlim(1, 1));
        _temporaryStore = new TemporaryTimelineStore(
            1,
            temporaryDirectory ?? TimelinePaths.TemporaryDirectory,
            timeProvider);
        _timeProvider = timeProvider ?? TimeProvider.System;
    }

    /// <summary>The full path of the persistent SQLite database.</summary>
    public string DatabasePath => _databasePath;

    /// <summary>Creates or migrates the database schema.</summary>
    public async Task InitializeAsync(CancellationToken cancellationToken = default)
    {
        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);
        }, cancellationToken).ConfigureAwait(false);
    }

    /// <summary>
    /// Imports a completed temporary session in one SQLite transaction. The source file is deleted only
    /// after the transaction commits when <paramref name="deleteTemporaryFile"/> is true.
    /// </summary>
    public async Task<Guid> ImportAsync(
        string temporaryFilePath,
        string? displayName = null,
        bool deleteTemporaryFile = false,
        CancellationToken cancellationToken = default)
    {
        var temporary = await _temporaryStore.ReadAsync(temporaryFilePath, cancellationToken).ConfigureAwait(false);
        var normalizedDisplayName = NormalizeDisplayName(displayName);

        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);
            await using var transaction = (SqliteTransaction)await connection
                .BeginTransactionAsync(cancellationToken).ConfigureAwait(false);

            await EnsureNotImportedAsync(connection, transaction, temporary.Metadata.SessionId, cancellationToken)
                .ConfigureAwait(false);

            await using (var insert = connection.CreateCommand())
            {
                insert.Transaction = transaction;
                insert.CommandText = """
                    INSERT INTO "Session"
                        (Id, FormatVersion, CreatedAtUtc, StartedAtUtc, ImportedAtUtc, DisplayName, EventCount)
                    VALUES
                        ($id, $format, $created, $started, $imported, $displayName, $eventCount);
                    """;
                AddParameter(insert, "$id", temporary.Metadata.SessionId.ToString("D"));
                AddParameter(insert, "$format", temporary.Metadata.FormatVersion);
                AddParameter(insert, "$created", FormatDate(temporary.Metadata.CreatedAtUtc));
                AddParameter(insert, "$started", FormatDate(temporary.Metadata.StartedAtUtc));
                AddParameter(insert, "$imported", FormatDate(_timeProvider.GetUtcNow()));
                AddParameter(insert, "$displayName", (object?)normalizedDisplayName ?? DBNull.Value);
                AddParameter(insert, "$eventCount", temporary.Events.Count);
                await insert.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
            }

            var sequence = 0;
            foreach (var timelineEvent in temporary.Events)
            {
                await InsertEventAsync(connection, transaction, temporary.Metadata.SessionId, sequence++, timelineEvent, cancellationToken)
                    .ConfigureAwait(false);
            }

            await transaction.CommitAsync(cancellationToken).ConfigureAwait(false);
        }, cancellationToken).ConfigureAwait(false);

        if (deleteTemporaryFile) File.Delete(temporary.FilePath);
        return temporary.Metadata.SessionId;
    }

    /// <summary>Lists persistent sessions, newest creation time first.</summary>
    public async Task<IReadOnlyList<PersistentTimelineSession>> ListAsync(
        CancellationToken cancellationToken = default)
    {
        var result = new List<PersistentTimelineSession>();
        if (!File.Exists(_databasePath))
        {
            return result;
        }

        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);
            await using var command = connection.CreateCommand();
            command.CommandText = """
                SELECT Id, CreatedAtUtc, StartedAtUtc, ImportedAtUtc, DisplayName, EventCount
                FROM "Session"
                ORDER BY CreatedAtUtc DESC, Id DESC;
                """;
            await using var reader = await command.ExecuteReaderAsync(cancellationToken).ConfigureAwait(false);
            while (await reader.ReadAsync(cancellationToken).ConfigureAwait(false))
                result.Add(ReadSession(reader));
        }, cancellationToken).ConfigureAwait(false);
        return result;
    }

    /// <summary>Loads one persistent session and its events, or returns <see langword="null"/> if absent.</summary>
    public async Task<PersistentTimelineSessionData?> GetAsync(
        Guid sessionId,
        CancellationToken cancellationToken = default)
    {
        if (!File.Exists(_databasePath))
        {
            return null;
        }

        PersistentTimelineSession? session = null;
        var events = new List<TimelineEvent>();
        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);

            await using (var sessionCommand = connection.CreateCommand())
            {
                sessionCommand.CommandText = """
                    SELECT Id, CreatedAtUtc, StartedAtUtc, ImportedAtUtc, DisplayName, EventCount
                    FROM "Session" WHERE Id = $id;
                    """;
                AddParameter(sessionCommand, "$id", sessionId.ToString("D"));
                await using var sessionReader = await sessionCommand.ExecuteReaderAsync(cancellationToken).ConfigureAwait(false);
                if (await sessionReader.ReadAsync(cancellationToken).ConfigureAwait(false)) session = ReadSession(sessionReader);
            }

            if (session is null) return;

            await using var eventCommand = connection.CreateCommand();
            eventCommand.CommandText = """
                SELECT EventId, Kind, Lane, EffectCategory, Source, Target, Action, Value, RelativeTicks, Uncertain,
                       PairingStartTicks, PairingEndTicks, PairedEventId
                FROM "Event" WHERE SessionId = $id ORDER BY Sequence;
                """;
            AddParameter(eventCommand, "$id", sessionId.ToString("D"));
            await using var eventReader = await eventCommand.ExecuteReaderAsync(cancellationToken).ConfigureAwait(false);
            while (await eventReader.ReadAsync(cancellationToken).ConfigureAwait(false)) events.Add(ReadEvent(eventReader));
        }, cancellationToken).ConfigureAwait(false);
        return session is null ? null : new PersistentTimelineSessionData(session, events);
    }

    /// <summary>Assigns a user display name. Passing <see langword="null"/> clears it.</summary>
    public async Task<bool> SetDisplayNameAsync(
        Guid sessionId,
        string? displayName,
        CancellationToken cancellationToken = default)
    {
        var normalized = NormalizeDisplayName(displayName);
        var changed = 0;
        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);
            await using var command = connection.CreateCommand();
            command.CommandText = "UPDATE \"Session\" SET DisplayName = $displayName WHERE Id = $id;";
            AddParameter(command, "$id", sessionId.ToString("D"));
            AddParameter(command, "$displayName", (object?)normalized ?? DBNull.Value);
            changed = await command.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
        }, cancellationToken).ConfigureAwait(false);
        return changed != 0;
    }

    /// <summary>Deletes one persistent session and its events. Returns false when it did not exist.</summary>
    public async Task<bool> DeleteAsync(Guid sessionId, CancellationToken cancellationToken = default)
    {
        if (!File.Exists(_databasePath))
        {
            return false;
        }

        var changed = 0;
        await WithDatabaseLockAsync(async () =>
        {
            await using var connection = await OpenConnectionAsync(cancellationToken).ConfigureAwait(false);
            await EnsureSchemaAsync(connection, cancellationToken).ConfigureAwait(false);
            await using var command = connection.CreateCommand();
            command.CommandText = "DELETE FROM \"Session\" WHERE Id = $id;";
            AddParameter(command, "$id", sessionId.ToString("D"));
            changed = await command.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
        }, cancellationToken).ConfigureAwait(false);
        return changed != 0;
    }

    private async Task WithDatabaseLockAsync(Func<Task> action, CancellationToken cancellationToken)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(_databasePath)!);
            await action().ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
        }
    }

    private async Task<SqliteConnection> OpenConnectionAsync(CancellationToken cancellationToken)
    {
        var connection = new SqliteConnection(_connectionString);
        await connection.OpenAsync(cancellationToken).ConfigureAwait(false);
        return connection;
    }

    private static async Task EnsureSchemaAsync(SqliteConnection connection, CancellationToken cancellationToken)
    {
        var version = 0;
        await using (var readVersion = connection.CreateCommand())
        {
            readVersion.CommandText = "PRAGMA user_version;";
            version = Convert.ToInt32(
                await readVersion.ExecuteScalarAsync(cancellationToken).ConfigureAwait(false),
                CultureInfo.InvariantCulture);
        }

        if (version > CurrentSchemaVersion)
            throw new NotSupportedException($"Timeline database schema version {version} is newer than supported version {CurrentSchemaVersion}.");
        if (version == CurrentSchemaVersion) return;
        if (version == 1)
        {
            await using var migration = connection.CreateCommand();
            migration.CommandText = """
                ALTER TABLE "Event" ADD COLUMN EffectCategory TEXT NOT NULL DEFAULT 'Unknown';
                PRAGMA user_version = 2;
                """;
            await migration.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
            return;
        }
        if (version != 0)
            throw new NotSupportedException($"Timeline database schema version {version} cannot be migrated.");

        await using var command = connection.CreateCommand();
        command.CommandText = """
            BEGIN IMMEDIATE;
            CREATE TABLE "Session" (
                Id TEXT PRIMARY KEY NOT NULL,
                FormatVersion INTEGER NOT NULL,
                CreatedAtUtc TEXT NOT NULL,
                StartedAtUtc TEXT NOT NULL,
                ImportedAtUtc TEXT NOT NULL,
                DisplayName TEXT NULL,
                EventCount INTEGER NOT NULL CHECK (EventCount >= 0)
            );
            CREATE TABLE "Event" (
                SessionId TEXT NOT NULL,
                Sequence INTEGER NOT NULL,
                EventId TEXT NOT NULL,
                Kind TEXT NOT NULL,
                Lane TEXT NOT NULL,
                EffectCategory TEXT NOT NULL DEFAULT 'Unknown',
                Source TEXT NULL,
                Target TEXT NULL,
                Action TEXT NULL,
                Value REAL NULL,
                RelativeTicks INTEGER NOT NULL CHECK (RelativeTicks >= 0),
                Uncertain INTEGER NOT NULL CHECK (Uncertain IN (0, 1)),
                PairingStartTicks INTEGER NULL,
                PairingEndTicks INTEGER NULL,
                PairedEventId TEXT NULL,
                PRIMARY KEY (SessionId, Sequence),
                UNIQUE (EventId),
                FOREIGN KEY (SessionId) REFERENCES "Session"(Id) ON DELETE CASCADE
            );
            CREATE INDEX IX_Event_Session_Sequence ON "Event"(SessionId, Sequence);
            PRAGMA user_version = 2;
            COMMIT;
            """;
        await command.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
    }

    private static async Task EnsureNotImportedAsync(
        SqliteConnection connection,
        SqliteTransaction transaction,
        Guid sessionId,
        CancellationToken cancellationToken)
    {
        await using var command = connection.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = "SELECT 1 FROM \"Session\" WHERE Id = $id;";
        AddParameter(command, "$id", sessionId.ToString("D"));
        if (await command.ExecuteScalarAsync(cancellationToken).ConfigureAwait(false) is not null)
            throw new InvalidOperationException($"Timeline session {sessionId:D} has already been imported.");
    }

    private static async Task InsertEventAsync(
        SqliteConnection connection,
        SqliteTransaction transaction,
        Guid sessionId,
        int sequence,
        TimelineEvent timelineEvent,
        CancellationToken cancellationToken)
    {
        await using var command = connection.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = """
            INSERT INTO "Event"
                (SessionId, Sequence, EventId, Kind, Lane, EffectCategory, Source, Target, Action, Value,
                 RelativeTicks, Uncertain, PairingStartTicks, PairingEndTicks, PairedEventId)
            VALUES
                ($sessionId, $sequence, $eventId, $kind, $lane, $effectCategory, $source, $target, $action, $value,
                 $ticks, $uncertain, $pairStart, $pairEnd, $pairedEventId);
            """;
        AddParameter(command, "$sessionId", sessionId.ToString("D"));
        AddParameter(command, "$sequence", sequence);
        AddParameter(command, "$eventId", timelineEvent.EventId.ToString("D"));
        AddParameter(command, "$kind", timelineEvent.Kind.ToString());
        AddParameter(command, "$lane", timelineEvent.Lane.ToString());
        AddParameter(command, "$effectCategory", timelineEvent.EffectCategory.ToString());
        AddParameter(command, "$source", (object?)timelineEvent.Source ?? DBNull.Value);
        AddParameter(command, "$target", (object?)timelineEvent.Target ?? DBNull.Value);
        AddParameter(command, "$action", (object?)timelineEvent.Action ?? DBNull.Value);
        AddParameter(command, "$value", (object?)timelineEvent.Value ?? DBNull.Value);
        AddParameter(command, "$ticks", timelineEvent.Timestamp.Ticks);
        AddParameter(command, "$uncertain", timelineEvent.Uncertain ? 1 : 0);
        AddParameter(command, "$pairStart", timelineEvent.Pairing is { } p ? (object)p.Start.Ticks : DBNull.Value);
        AddParameter(command, "$pairEnd", timelineEvent.Pairing is { } p2 ? (object)p2.End.Ticks : DBNull.Value);
        AddParameter(command, "$pairedEventId", timelineEvent.Pairing?.PairedEventId is { } id
            ? (object)id.ToString("D")
            : DBNull.Value);
        await command.ExecuteNonQueryAsync(cancellationToken).ConfigureAwait(false);
    }

    private static PersistentTimelineSession ReadSession(SqliteDataReader reader) => new()
    {
        SessionId = Guid.Parse(reader.GetString(0)),
        CreatedAtUtc = ParseDate(reader.GetString(1)),
        StartedAtUtc = ParseDate(reader.GetString(2)),
        ImportedAtUtc = ParseDate(reader.GetString(3)),
        DisplayName = reader.IsDBNull(4) ? null : reader.GetString(4),
        EventCount = reader.GetInt32(5)
    };

    private static TimelineEvent ReadEvent(SqliteDataReader reader)
    {
        var pairingStart = reader.IsDBNull(10) ? (long?)null : reader.GetInt64(10);
        var pairingEnd = reader.IsDBNull(11) ? (long?)null : reader.GetInt64(11);
        var pairedEventId = reader.IsDBNull(12) ? (Guid?)null : Guid.Parse(reader.GetString(12));
        var pairing = pairingStart.HasValue && pairingEnd.HasValue
            ? new TimelinePairingSpan(TimeSpan.FromTicks(pairingStart.Value), TimeSpan.FromTicks(pairingEnd.Value), pairedEventId)
            : null;
        return new TimelineEvent
        {
            EventId = Guid.Parse(reader.GetString(0)),
            Kind = Enum.Parse<TimelineEventKind>(reader.GetString(1)),
            Lane = Enum.Parse<TimelineLane>(reader.GetString(2)),
            EffectCategory = Enum.Parse<TimelineEffectCategory>(reader.GetString(3)),
            Source = reader.IsDBNull(4) ? null : reader.GetString(4),
            Target = reader.IsDBNull(5) ? null : reader.GetString(5),
            Action = reader.IsDBNull(6) ? null : reader.GetString(6),
            Value = reader.IsDBNull(7) ? null : reader.GetDouble(7),
            Timestamp = TimeSpan.FromTicks(reader.GetInt64(8)),
            Uncertain = reader.GetInt64(9) != 0,
            Pairing = pairing
        };
    }

    private static string? NormalizeDisplayName(string? displayName)
    {
        if (string.IsNullOrWhiteSpace(displayName)) return null;
        var value = displayName.Trim();
        if (value.Length > 200) throw new ArgumentException("Display name cannot exceed 200 characters.", nameof(displayName));
        return value;
    }

    private static void AddParameter(SqliteCommand command, string name, object value) =>
        command.Parameters.AddWithValue(name, value);

    private static string FormatDate(DateTimeOffset value) => value.UtcDateTime.ToString("O", CultureInfo.InvariantCulture);
    private static DateTimeOffset ParseDate(string value) => DateTimeOffset.Parse(
        value, CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind);
}
