namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class DpsAggregatorTests
{
    private static CombatEvent Damage(string source, long value, long timestampMs, string rawText = "") => new()
    {
        Type = CombatEventType.Damage,
        Source = source,
        Target = "target",
        Value = value,
        DamageType = DamageType.Physical,
        TimestampMs = timestampMs,
        RawText = rawText,
    };

    [TestMethod]
    public void Snapshot_SumsDamagePerSourceInDescendingOrder()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(Damage("B", 400, 1000));
        aggregator.Add(Damage("A", 200, 2000));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(700L, snapshot.TotalDamage);
        Assert.AreEqual(2, snapshot.Actors.Count);
        Assert.AreEqual("B", snapshot.Actors[0].Name);
        Assert.AreEqual(400L, snapshot.Actors[0].Damage);
        Assert.AreEqual("A", snapshot.Actors[1].Name);
        Assert.AreEqual(300L, snapshot.Actors[1].Damage);
        Assert.AreEqual(400.0 / 700.0, snapshot.Actors[0].Share, 1e-9);
        Assert.AreEqual(300.0 / 700.0, snapshot.Actors[1].Share, 1e-9);
    }

    [TestMethod]
    public void Snapshot_UsesElapsedTimeForDps()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 1000, 0));
        aggregator.Add(Damage("A", 1000, 10_000));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(10.0, snapshot.DurationSeconds, 1e-9);
        Assert.AreEqual(200.0, snapshot.TotalDps, 1e-9);
        Assert.AreEqual(200.0, snapshot.Actors[0].Dps, 1e-9);
    }

    [TestMethod]
    public void Snapshot_UsesMinimumOneSecondDurationForInitialBurst()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100_000, 10_000));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(1.0, snapshot.DurationSeconds, 1e-9);
        Assert.AreEqual(100_000.0, snapshot.TotalDps, 1e-9);
        Assert.AreEqual(100_000.0, snapshot.Actors[0].Dps, 1e-9);
    }

    [TestMethod]
    public void Snapshot_ExtendsDurationToRequestedTime()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 1000, 0));
        aggregator.Add(Damage("A", 1000, 10_000));

        var snapshot = aggregator.Snapshot(15_000);

        Assert.AreEqual(15.0, snapshot.DurationSeconds, 1e-9);
        Assert.AreEqual(2_000.0 / 15.0, snapshot.TotalDps, 1e-9);
        Assert.AreEqual(15_000L, snapshot.EndMs);
    }

    [TestMethod]
    public void Snapshot_IgnoresNonDamageEvents()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(new CombatEvent { Type = CombatEventType.Heal, Source = "A", Value = 500, TimestampMs = 0 });

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(2, aggregator.EventCount);
        Assert.AreEqual(1, aggregator.DamageCount);
        Assert.AreEqual(100L, snapshot.TotalDamage);
    }

    [TestMethod]
    public void Snapshot_CountsDamageWithoutSource()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(new CombatEvent { Type = CombatEventType.Damage, Value = 50, TimestampMs = 0 });

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(1, aggregator.UnknownSourceCount);
        Assert.AreEqual(100L, snapshot.TotalDamage);
        Assert.AreEqual(1, snapshot.Actors.Count);
    }

    [TestMethod]
    public void Add_DropsRetransmittedDamageWithinDuplicateWindow()
    {
        var aggregator = new DpsAggregator();
        const string rawText = "木人に[PHYS]15202ダメージ。";
        var first = Damage("A", 15_202, 1000, rawText);
        var duplicate = Damage("A", 15_202, 1219, rawText);

        aggregator.Add(first);
        aggregator.Add(duplicate);

        Assert.AreEqual(15_202L, aggregator.Snapshot().TotalDamage);
        Assert.AreEqual(1, aggregator.DuplicateDamageCount);
    }

    [TestMethod]
    public void Add_KeepsSameDamageAfterDuplicateWindow()
    {
        var aggregator = new DpsAggregator();
        const string rawText = "木人に[PHYS]15202ダメージ。";
        var first = Damage("A", 15_202, 1000, rawText);
        var later = Damage("A", 15_202, 2000, rawText);

        aggregator.Add(first);
        aggregator.Add(later);

        Assert.AreEqual(30_404L, aggregator.Snapshot().TotalDamage);
        Assert.AreEqual(0, aggregator.DuplicateDamageCount);
    }

    [TestMethod]
    public void SnapshotWindow_OnlyIncludesRecentSamples()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(Damage("A", 200, 9_000));
        aggregator.Add(Damage("A", 300, 10_000));

        var snapshot = aggregator.SnapshotWindow(10_000, 2_000);

        Assert.AreEqual(500L, snapshot.TotalDamage);
        Assert.AreEqual(9_000L, snapshot.StartMs);
        Assert.AreEqual(10_000L, snapshot.EndMs);
    }

    [TestMethod]
    public void SnapshotWindow_RejectsNonPositiveWindow()
    {
        var aggregator = new DpsAggregator();

        Assert.ThrowsException<ArgumentOutOfRangeException>(() => aggregator.SnapshotWindow(0, 0));
    }

    [TestMethod]
    public void Snapshot_WithoutDamage_ReturnsEmpty()
    {
        var aggregator = new DpsAggregator();

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(0L, snapshot.TotalDamage);
        Assert.AreEqual(0, snapshot.Actors.Count);
    }

    [TestMethod]
    public void Reset_ClearsEverything()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A", 100, 0));

        aggregator.Reset();

        Assert.AreEqual(0, aggregator.EventCount);
        Assert.AreEqual(0, aggregator.DamageCount);
        Assert.AreEqual(0, aggregator.Snapshot().Actors.Count);
    }

    [TestMethod]
    public void Snapshot_SeparatesSameNameOnDifferentWorlds()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A@Ultima", 100, 0));
        aggregator.Add(Damage("A@Bahamut", 200, 0));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(2, snapshot.Actors.Count);
        Assert.AreEqual("A@Bahamut", snapshot.Actors[0].DisplayName);
        Assert.AreEqual("A@Ultima", snapshot.Actors[1].DisplayName);
        Assert.AreEqual(300L, snapshot.TotalDamage);
    }

    [TestMethod]
    public void Snapshot_MergesSameNameOnSameWorld()
    {
        var aggregator = new DpsAggregator();
        aggregator.Add(Damage("A@Ultima", 100, 0));
        aggregator.Add(Damage("A@Ultima", 200, 0));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(1, snapshot.Actors.Count);
        Assert.AreEqual(300L, snapshot.Actors[0].Damage);
    }

    [TestMethod]
    public void Snapshot_MergesPetDamageIntoOwner()
    {
        var aggregator = new DpsAggregator();
        aggregator.Pets.Register("カーバンクル", "A@Ultima");
        aggregator.Add(Damage("A@Ultima", 100, 0));
        aggregator.Add(Damage("カーバンクル", 400, 0));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(1, snapshot.Actors.Count);
        Assert.AreEqual("A@Ultima", snapshot.Actors[0].DisplayName);
        Assert.AreEqual(500L, snapshot.Actors[0].Damage);
        Assert.AreEqual(400L, snapshot.Actors[0].PetDamage);
        Assert.AreEqual(400L, snapshot.TotalPetDamage);
        Assert.IsFalse(snapshot.Actors[0].IsPet);
    }

    [TestMethod]
    public void Snapshot_KeepsPetWithoutOwnerAsItsOwnActor()
    {
        var aggregator = new DpsAggregator();
        aggregator.Pets.RegisterUnknown("カーバンクル");
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(Damage("カーバンクル", 400, 0));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(2, snapshot.Actors.Count);
        Assert.AreEqual("カーバンクル", snapshot.Actors[0].Name);
        Assert.IsTrue(snapshot.Actors[0].IsPet);
        Assert.AreEqual(0L, snapshot.Actors[0].PetDamage);
    }

    [TestMethod]
    public void Snapshot_MergesNinjaCloneAfterOwnerIsLearned()
    {
        var aggregator = new DpsAggregator();
        aggregator.Pets.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Raika Sebastier@Unicorn",
            Action = "分身の術",
            TimestampMs = 1000,
        });
        aggregator.Add(new CombatEvent
        {
            Type = CombatEventType.Damage,
            Source = "分身",
            Target = "ゼロムス",
            Value = 47147,
            TimestampMs = 2000,
        });

        var snapshot = aggregator.Snapshot(3000);
        Assert.AreEqual(1, snapshot.Actors.Count);
        Assert.AreEqual("Raika Sebastier@Unicorn", snapshot.Actors[0].DisplayName);
        Assert.AreEqual(47147, snapshot.Actors[0].PetDamage);
    }

    [TestMethod]
    public void Snapshot_DoesNotMergePetsWhenDisabled()
    {
        var aggregator = new DpsAggregator { MergePets = false };
        aggregator.Pets.Register("カーバンクル", "A");
        aggregator.Add(Damage("A", 100, 0));
        aggregator.Add(Damage("カーバンクル", 400, 0));

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(2, snapshot.Actors.Count);
        Assert.AreEqual(0L, snapshot.TotalPetDamage);
    }

    [TestMethod]
    public void Reset_KeepsPetRegistrations()
    {
        var aggregator = new DpsAggregator();
        aggregator.Pets.Register("カーバンクル", "A");

        aggregator.Reset();

        Assert.AreEqual(1, aggregator.Pets.Count);
    }
}