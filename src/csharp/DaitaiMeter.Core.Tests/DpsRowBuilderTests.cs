using DaitaiMeter.Core;
using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class DpsRowBuilderTests
{
    [TestMethod]
    public void Build_ReturnsEmptyForNullSnapshot()
    {
        var rows = DpsRowBuilder.Build(null, new NameAnonymizer());

        Assert.IsFalse(rows.HasData);
        Assert.IsNull(rows.Average);
        Assert.IsNull(rows.Registered);
        Assert.AreEqual(0, rows.Members.Count);
    }

    [TestMethod]
    public void Build_ReturnsEmptyForSnapshotWithoutActors()
    {
        var rows = DpsRowBuilder.Build(new DpsSnapshot(), new NameAnonymizer());

        Assert.IsFalse(rows.HasData);
    }

    [TestMethod]
    public void Build_ScalesRatioAgainstTopDps()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calm Vincent", 5_000)),
            new NameAnonymizer());

        Assert.AreEqual(1_000, rows.MaxDps, 1e-6);
        Assert.AreEqual(1.0, rows.Members[0].Ratio, 1e-9);
        Assert.AreEqual(0.5, rows.Members[1].Ratio, 1e-9);
    }

    [TestMethod]
    public void Build_SortsMembersByDpsDescending()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 1_000), ("Calm Vincent", 9_000), ("Mirage Noir", 5_000)),
            new NameAnonymizer());

        CollectionAssert.AreEqual(
            new[] { "Player B", "Player C", "Player A" },
            rows.Members.Select(row => row.Label).ToArray());
    }

    [TestMethod]
    public void Build_ComputesAverageFromNonPetActors()
    {
        var snapshot = new DpsSnapshot
        {
            DurationSeconds = 10,
            TotalDamage = 30_000,
            TotalDps = 3_000,
            Actors = new[]
            {
                Actor("Calocen Rieti", 20_000, 2_000),
                Actor("Calm Vincent", 10_000, 1_000),
                new ActorDps { Name = "カーバンクル", Damage = 0, Dps = 0, IsPet = true },
            },
        };

        var rows = DpsRowBuilder.Build(snapshot, new NameAnonymizer(), partySize: 2);

        Assert.IsNotNull(rows.Average);
        Assert.AreEqual(1_500, rows.Average.Dps, 1e-6);
        Assert.AreEqual(15_000, rows.Average.Damage);
        Assert.AreEqual(DpsRowBuilder.AverageLabel, rows.Average.Label);
        Assert.AreEqual(DpsRowBuilder.AverageKey, rows.Average.Key);
    }

    [TestMethod]
    public void Build_UsesConfiguredPartySizeForAverage()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 8_000)),
            new NameAnonymizer(),
            partySize: 8);

        Assert.IsNotNull(rows.Average);
        Assert.AreEqual(100, rows.Average.Dps, 1e-6);
        Assert.AreEqual(1_000, rows.Average.Damage);
    }

    [TestMethod]
    public void Build_RejectsInvalidPartySize()
    {
        Assert.ThrowsException<ArgumentOutOfRangeException>(() =>
            DpsRowBuilder.Build(
                Snapshot(("Calocen Rieti", 8_000)),
                new NameAnonymizer(),
                partySize: 0));
    }

    [TestMethod]
    public void Build_HidesRegisteredRowWhenNothingRegistered()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calm Vincent", 5_000)),
            new NameAnonymizer());

        Assert.IsNull(rows.Registered);
        Assert.AreEqual(2, rows.Members.Count);
    }

    [TestMethod]
    public void Build_PullsRegisteredActorOutOfMembers()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };

        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calm Vincent", 5_000)),
            anonymizer);

        Assert.IsNotNull(rows.Registered);
        Assert.AreEqual("Calocen Rieti", rows.Registered.Label);
        Assert.AreEqual(DpsRowBuilder.RegisteredKey, rows.Registered.Key);
        Assert.IsTrue(rows.Registered.IsRegistered);
        Assert.AreEqual(1, rows.Members.Count);
        Assert.AreEqual("Player A", rows.Members[0].Label);
    }

    [TestMethod]
    public void Build_KeepsRegisteredRowHiddenWhenRegisteredActorIsAbsent()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };

        var rows = DpsRowBuilder.Build(
            Snapshot(("Calm Vincent", 5_000), ("Mirage Noir", 4_000)),
            anonymizer);

        Assert.IsNull(rows.Registered);
        Assert.AreEqual(2, rows.Members.Count);
    }

    [TestMethod]
    public void Build_MergesOcrSlipIntoOneRow()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calocen Pieti", 5_000)),
            new NameAnonymizer());

        Assert.AreEqual(1, rows.Members.Count);
        Assert.AreEqual("Player A", rows.Members[0].Label);
    }

    [TestMethod]
    public void Build_UsesStableKeysAcrossRefreshes()
    {
        var anonymizer = new NameAnonymizer();
        var first = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calm Vincent", 5_000)),
            anonymizer);
        var second = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 5_000), ("Calm Vincent", 10_000)),
            anonymizer);

        CollectionAssert.AreEquivalent(
            first.Members.Select(row => row.Key).ToArray(),
            second.Members.Select(row => row.Key).ToArray());
        Assert.AreEqual("Player B", second.Members[0].Label);
    }

    [TestMethod]
    public void Build_ClampsRatioWhenDpsIsZero()
    {
        var rows = DpsRowBuilder.Build(Snapshot(("Calocen Rieti", 0)), new NameAnonymizer());

        Assert.AreEqual(0.0, rows.Members[0].Ratio, 1e-9);
        Assert.AreEqual(0.0, rows.Average!.Ratio, 1e-9);
    }

    [TestMethod]
    public void Build_CanKeepPlayerNamesVisible()
    {
        var rows = DpsRowBuilder.Build(
            Snapshot(("Calocen Rieti", 10_000), ("Calm Vincent", 5_000)),
            new NameAnonymizer(),
            anonymizePlayers: false);

        CollectionAssert.AreEqual(
            new[] { "Calocen Rieti", "Calm Vincent" },
            rows.Members.Select(row => row.Label).ToArray());
    }

    private static DpsSnapshot Snapshot(params (string Name, long Damage)[] actors)
    {
        const double durationSeconds = 10;
        var list = new List<ActorDps>(actors.Length);
        long total = 0;
        foreach (var (name, damage) in actors)
        {
            list.Add(Actor(name, damage, damage / durationSeconds));
            total += damage;
        }

        return new DpsSnapshot
        {
            DurationSeconds = durationSeconds,
            TotalDamage = total,
            TotalDps = total / durationSeconds,
            Actors = list,
        };
    }

    private static ActorDps Actor(string name, long damage, double dps) => new()
    {
        Name = name,
        Damage = damage,
        Dps = dps,
    };
}
