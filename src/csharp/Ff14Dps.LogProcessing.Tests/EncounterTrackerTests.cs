namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class EncounterTrackerTests
{
    private static CombatEvent Damage(string source, long value, long timestampMs) => new()
    {
        Type = CombatEventType.Damage,
        Source = source,
        Target = "target",
        Value = value,
        DamageType = DamageType.Physical,
        TimestampMs = timestampMs,
    };

    private static CombatEvent Heal(string source, long value, long timestampMs) => new()
    {
        Type = CombatEventType.Heal,
        Source = source,
        Target = "target",
        Value = value,
        Resource = HealResource.Hp,
        TimestampMs = timestampMs,
    };

    [TestMethod]
    public void DefaultIdleTimeout_IsNinetySeconds()
    {
        Assert.AreEqual(90_000L, EncounterTracker.DefaultIdleTimeoutMs);
    }

    [TestMethod]
    public void Add_StartsEncounterOnBuffGain()
    {
        var tracker = new EncounterTracker();

        tracker.Add(new CombatEvent
        {
            Type = CombatEventType.BuffGain,
            Target = "A",
            Action = "Buff",
            TimestampMs = 1_000,
        });

        Assert.IsTrue(tracker.InCombat);
        Assert.AreEqual(1_000L, tracker.Current!.StartMs);
    }

    [TestMethod]
    public void Add_StartsEncounterOnDamage()
    {
        var tracker = new EncounterTracker();

        Assert.IsFalse(tracker.InCombat);
        tracker.Add(Damage("A", 100, 1_000));

        Assert.IsTrue(tracker.InCombat);
        Assert.IsNotNull(tracker.Current);
        Assert.AreEqual(1L, tracker.Current.Id);
        Assert.AreEqual(1_000L, tracker.Current.StartMs);
        Assert.AreEqual(0, tracker.Completed.Count);
    }

    [TestMethod]
    public void Add_IgnoresEventsThatDoNotTrigger()
    {
        var tracker = new EncounterTracker(30_000, EncounterTrigger.Damage);

        tracker.Add(new CombatEvent { Type = CombatEventType.BuffGain, Source = "A", TimestampMs = 0 });
        tracker.Add(Heal("A", 100, 0));

        Assert.IsFalse(tracker.InCombat);
        Assert.AreEqual(0, tracker.Aggregator.EventCount);
    }

    [TestMethod]
    public void Add_EndsEncounterWhenIdleTimeoutPassed()
    {
        var tracker = new EncounterTracker(10_000);
        tracker.Add(Damage("A", 100, 0));

        var ended = tracker.Add(Damage("A", 200, 20_000));

        Assert.IsNotNull(ended);
        Assert.AreEqual(1L, ended.Id);
        Assert.AreEqual(0L, ended.StartMs);
        Assert.AreEqual(0L, ended.EndMs);
        Assert.AreEqual(100L, ended.TotalDamage);
        Assert.IsFalse(ended.IsActive);
        Assert.AreEqual(1, tracker.Completed.Count);

        // 新しい戦闘が始まっている。
        Assert.IsTrue(tracker.InCombat);
        Assert.AreEqual(2L, tracker.Current!.Id);
        Assert.AreEqual(200L, tracker.Current.TotalDamage);
    }

    [TestMethod]
    public void Add_KeepsEncounterAliveWithinIdleTimeout()
    {
        var tracker = new EncounterTracker(10_000);
        tracker.Add(Damage("A", 100, 0));

        var ended = tracker.Add(Damage("A", 200, 10_000));

        Assert.IsNull(ended);
        Assert.AreEqual(1L, tracker.Current!.Id);
        Assert.AreEqual(300L, tracker.Current.TotalDamage);
    }

    [TestMethod]
    public void Update_EndsEncounterAfterIdleTimeout()
    {
        var tracker = new EncounterTracker(10_000);
        tracker.Add(Damage("A", 100, 0));

        Assert.IsNull(tracker.Update(10_000));
        Assert.IsTrue(tracker.InCombat);

        var ended = tracker.Update(10_001);

        Assert.IsNotNull(ended);
        Assert.AreEqual(1L, ended.Id);
        Assert.IsFalse(tracker.InCombat);
        Assert.IsNull(tracker.Current);
    }

    [TestMethod]
    public void Update_WithoutEncounter_DoesNothing()
    {
        var tracker = new EncounterTracker();

        Assert.IsNull(tracker.Update(1_000_000));
        Assert.AreEqual(0, tracker.Completed.Count);
    }

    [TestMethod]
    public void Finish_ClosesActiveEncounter()
    {
        var tracker = new EncounterTracker();
        tracker.Add(Damage("A", 100, 0));

        var finished = tracker.Finish();

        Assert.IsNotNull(finished);
        Assert.AreEqual(1L, finished.Id);
        Assert.IsFalse(tracker.InCombat);
        Assert.IsNull(tracker.Finish());
    }

    [TestMethod]
    public void AddRange_ReturnsEveryEndedEncounter()
    {
        var tracker = new EncounterTracker(10_000);

        var ended = tracker.AddRange(new[]
        {
            Damage("A", 100, 0),
            Damage("A", 200, 20_000),
            Damage("A", 300, 40_000),
        });

        Assert.AreEqual(2, ended.Count);
        Assert.AreEqual(1L, ended[0].Id);
        Assert.AreEqual(2L, ended[1].Id);
        Assert.AreEqual(2, tracker.Completed.Count);
        Assert.AreEqual(300L, tracker.Current!.TotalDamage);
    }

    [TestMethod]
    public void AddRange_WithoutEndings_ReturnsEmpty()
    {
        var tracker = new EncounterTracker();

        var ended = tracker.AddRange(new[] { Damage("A", 100, 0), Damage("A", 200, 1_000) });

        Assert.AreEqual(0, ended.Count);
        Assert.AreEqual(300L, tracker.Current!.TotalDamage);
    }

    [TestMethod]
    public void EncounterStartedAndEnded_AreRaised()
    {
        var tracker = new EncounterTracker(10_000);
        var started = new List<long>();
        var ended = new List<long>();
        tracker.EncounterStarted += (_, encounter) => started.Add(encounter.Id);
        tracker.EncounterEnded += (_, encounter) => ended.Add(encounter.Id);

        tracker.Add(Damage("A", 100, 0));
        tracker.Add(Damage("A", 200, 20_000));

        CollectionAssert.AreEqual(new[] { 1L, 2L }, started);
        CollectionAssert.AreEqual(new[] { 1L }, ended);
    }

    [TestMethod]
    public void Reset_ClearsEncountersButKeepsPets()
    {
        var tracker = new EncounterTracker();
        tracker.Pets.Register("カーバンクル", "A");
        tracker.Add(Damage("A", 100, 0));
        tracker.Finish();

        tracker.Reset();

        Assert.IsFalse(tracker.InCombat);
        Assert.AreEqual(0, tracker.Completed.Count);
        Assert.AreEqual(0, tracker.Aggregator.EventCount);
        Assert.AreEqual(1, tracker.Pets.Count);
    }

    [TestMethod]
    public void Constructor_RejectsNonPositiveTimeout()
    {
        Assert.ThrowsException<ArgumentOutOfRangeException>(() => new EncounterTracker(0));
        Assert.ThrowsException<ArgumentOutOfRangeException>(() => new EncounterTracker(-1));
    }

    [TestMethod]
    public void Add_RejectsNull()
    {
        var tracker = new EncounterTracker();

        Assert.ThrowsException<ArgumentNullException>(() => tracker.Add(null!));
    }

    [TestMethod]
    public void Pets_AreSharedWithAggregator()
    {
        var tracker = new EncounterTracker();
        tracker.Pets.Register("カーバンクル", "A");

        tracker.Add(Damage("A", 100, 0));
        tracker.Add(Damage("カーバンクル", 400, 0));

        Assert.AreEqual(1, tracker.Current!.Actors.Count);
        Assert.AreEqual(500L, tracker.Current.TotalDamage);
        Assert.AreEqual(400L, tracker.Current.Actors[0].PetDamage);
    }
}
