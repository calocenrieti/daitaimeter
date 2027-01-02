using DaitaiMeter.Core.Timeline;
using Microsoft.Data.Sqlite;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class TimelineStorageTests
{
    private string _directory = null!;

    [TestInitialize]
    public void Initialize()
    {
        _directory = Path.Combine(Path.GetTempPath(), "DaitaiMeterTimelineTests", Guid.NewGuid().ToString("N"));
    }

    [TestCleanup]
    public void Cleanup()
    {
        SqliteConnection.ClearAllPools();
        if (Directory.Exists(_directory))
        {
            Directory.Delete(_directory, recursive: true);
        }
    }

    [TestMethod]
    public void Anonymizer_ReplacesAllyAndUnknownNames()
    {
        var anonymizer = new TimelineAnonymizer();
        anonymizer.RegisterAlly("Secret Hero");
        anonymizer.RegisterEnemy("Known Boss");

        var ally = anonymizer.Classify("Secret Hero", TimelineLane.Ally);
        var enemy = anonymizer.Classify("Known Boss", TimelineLane.Unknown);
        var unknown = anonymizer.Classify("Unknown Japanese Name", TimelineLane.Unknown);

        Assert.AreEqual(TimelineLane.Ally, ally.Lane);
        Assert.AreEqual("Ally 1", ally.Name);
        Assert.AreEqual(TimelineLane.Enemy, enemy.Lane);
        Assert.AreEqual("Known Boss", enemy.Name);
        Assert.AreEqual(TimelineLane.Unknown, unknown.Lane);
        Assert.AreEqual("Unknown 2", unknown.Name);
        Assert.IsFalse(unknown.Name!.Contains("Unknown Japanese Name", StringComparison.Ordinal));
    }

    [TestMethod]
    public async Task TemporaryStore_SanitizesLegacyPlayerNamesMisclassifiedAsEnemies()
    {
        var store = new TemporaryTimelineStore(5, _directory);
        await using var writer = await store.CreateSessionAsync();
        await writer.AppendAsync(new TimelineEvent
        {
            Kind = TimelineEventKind.Damage,
            Lane = TimelineLane.Enemy,
            Source = "Lalako Munimuni",
            Target = "Ally 41",
            Action = "被ダメージ",
            Timestamp = TimeSpan.FromSeconds(1),
        });
        await writer.CompleteAsync();

        var session = await store.ReadAsync((await store.ListAsync())[0].FilePath);

        Assert.AreEqual(TimelineLane.Ally, session.Events[0].Lane);
        Assert.AreEqual("Ally 42", session.Events[0].Source);
        Assert.AreEqual("Ally 41", session.Events[0].Target);
    }

    [TestMethod]
    public void Anonymizer_UpgradesUnknownAfterEnemyIsEstablished()
    {
        var anonymizer = new TimelineAnonymizer();
        var unknown = anonymizer.Classify("Zeon", TimelineLane.Unknown);
        anonymizer.RegisterEnemy("Zeon");

        var enemy = anonymizer.Classify("Zeon", TimelineLane.Unknown);

        StringAssert.StartsWith(unknown.Name, "Unknown ");
        Assert.AreEqual("Zeon", enemy.Name);
        Assert.AreEqual(TimelineLane.Enemy, enemy.Lane);
    }

    [TestMethod]
    public void Anonymizer_ConflictingEnemyClassificationKeepsExistingAllyAnonymous()
    {
        var anonymizer = new TimelineAnonymizer();
        anonymizer.RegisterAlly("OCR Actor");

        anonymizer.RegisterEnemy("OCR Actor");
        var actor = anonymizer.Classify("OCR Actor", TimelineLane.Enemy);

        Assert.AreEqual(TimelineLane.Ally, actor.Lane);
        Assert.AreEqual("Ally 1", actor.Name);
    }

    [TestMethod]
    public void Anonymizer_ConflictingAllyClassificationUpgradesEnemyToAnonymousAlly()
    {
        var anonymizer = new TimelineAnonymizer();
        anonymizer.RegisterEnemy("OCR Actor");

        anonymizer.RegisterAlly("OCR Actor");
        var actor = anonymizer.Classify("OCR Actor", TimelineLane.Enemy);

        Assert.AreEqual(TimelineLane.Ally, actor.Lane);
        Assert.AreEqual("Ally 1", actor.Name);
    }

    [TestMethod]
    public async Task TemporaryStore_PrunesToConfiguredCount()
    {
        var store = new TemporaryTimelineStore(1, _directory);
        await using (var first = await store.CreateSessionAsync())
        {
            await first.CompleteAsync();
        }
        await using (var second = await store.CreateSessionAsync())
        {
            await second.CompleteAsync();
        }

        var sessions = await store.ListAsync();

        Assert.AreEqual(1, sessions.Count);
    }

    [TestMethod]
    public async Task PersistentStore_ListWithoutDatabase_ReturnsEmptyWithoutCreatingFile()
    {
        var databasePath = Path.Combine(_directory, "timeline.db");
        var store = new PersistentTimelineStore(databasePath);

        var sessions = await store.ListAsync();

        Assert.AreEqual(0, sessions.Count);
        Assert.IsFalse(File.Exists(databasePath));
    }

    [TestMethod]
    public async Task PersistentStore_MigratesVersionOneEffectCategory()
    {
        Directory.CreateDirectory(_directory);
        var databasePath = Path.Combine(_directory, "timeline.db");
        var builder = new SqliteConnectionStringBuilder { DataSource = databasePath };
        await using (var connection = new SqliteConnection(builder.ToString()))
        {
            await connection.OpenAsync();
            await using var command = connection.CreateCommand();
            command.CommandText = """
                CREATE TABLE "Session" (Id TEXT PRIMARY KEY);
                CREATE TABLE "Event" (SessionId TEXT NOT NULL, Sequence INTEGER NOT NULL);
                PRAGMA user_version = 1;
                """;
            await command.ExecuteNonQueryAsync();
        }

        var store = new PersistentTimelineStore(databasePath);
        await store.InitializeAsync();

        await using var check = new SqliteConnection(builder.ToString());
        await check.OpenAsync();
        await using var version = check.CreateCommand();
        version.CommandText = "PRAGMA user_version;";
        Assert.AreEqual(PersistentTimelineStore.CurrentSchemaVersion, Convert.ToInt32(await version.ExecuteScalarAsync()));
        await using var column = check.CreateCommand();
        column.CommandText = "SELECT 1 FROM pragma_table_info('Event') WHERE name = 'EffectCategory';";
        Assert.IsNotNull(await column.ExecuteScalarAsync());
    }

    [TestMethod]
    public async Task PersistentStore_ImportsAndLoadsNamedSession()
    {
        var temporaryDirectory = Path.Combine(_directory, "temporary");
        var databasePath = Path.Combine(_directory, "timeline.db");
        var temporary = new TemporaryTimelineStore(5, temporaryDirectory);
        var sessionId = Guid.NewGuid();
        await using (var writer = await temporary.CreateSessionAsync(new TimelineSessionMetadata
        {
            SessionId = sessionId,
            CreatedAtUtc = DateTimeOffset.UtcNow,
            StartedAtUtc = DateTimeOffset.UtcNow,
        }))
        {
            await writer.AppendAsync(new TimelineEvent
            {
                EventId = Guid.NewGuid(),
                Kind = TimelineEventKind.BuffGain,
                Lane = TimelineLane.Enemy,
                EffectCategory = TimelineEffectCategory.Debuff,
                Source = "Known Boss",
                Action = "Dangerous Effect",
                Timestamp = TimeSpan.FromSeconds(12),
            });
            await writer.CompleteAsync();
        }

        var persistent = new PersistentTimelineStore(databasePath, temporaryDirectory: temporaryDirectory);
        var importedId = await persistent.ImportAsync(temporary.GetSessionPath(sessionId), "零式 1層");
        var loaded = await persistent.GetAsync(importedId);

        Assert.IsNotNull(loaded);
        Assert.AreEqual("零式 1層", loaded.Session.DisplayName);
        Assert.AreEqual(1, loaded.Events.Count);
        Assert.AreEqual("Dangerous Effect", loaded.Events[0].Action);
        Assert.AreEqual(TimelineEffectCategory.Debuff, loaded.Events[0].EffectCategory);
    }
}
