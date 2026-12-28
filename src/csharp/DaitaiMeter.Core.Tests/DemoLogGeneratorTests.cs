using DaitaiMeter.Core;
using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class DemoLogGeneratorTests
{
    [TestMethod]
    public void Advance_ProducesNothingBeforeFirstTick()
    {
        var generator = new DemoLogGenerator(startMs: 1_000);

        Assert.AreEqual(0, generator.Advance(999).Count);
    }

    [TestMethod]
    public void Advance_ProducesRecordsUpToRequestedTime()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);

        var records = generator.Advance(1_000);

        Assert.AreEqual(11, records.Count);
        Assert.AreEqual(1_100, generator.NextMs);
    }

    [TestMethod]
    public void Advance_KeepsTimestampsIncreasing()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);

        var records = generator.Advance(2_000);

        for (var i = 1; i < records.Count; i++)
        {
            Assert.IsTrue(records[i].CaptureTimeMs > records[i - 1].CaptureTimeMs);
        }
    }

    [TestMethod]
    public void GeneratedLines_AreParsedIntoDamageEvents()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);
        var parser = new BattleLogParser();
        var tracker = new EncounterTracker();

        foreach (var record in generator.Advance(5_000))
        {
            foreach (var combatEvent in parser.Parse(record))
            {
                tracker.Add(combatEvent);
            }
        }

        Assert.AreEqual(0, parser.UnparsedCount);
        Assert.IsTrue(tracker.Aggregator.DamageCount > 0);
        Assert.IsTrue(tracker.InCombat);
    }

    [TestMethod]
    public void GeneratedLines_FeedTheRowBuilder()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);
        var parser = new BattleLogParser();
        var tracker = new EncounterTracker();
        var anonymizer = new NameAnonymizer();

        foreach (var record in generator.Advance(10_000))
        {
            foreach (var combatEvent in parser.Parse(record))
            {
                tracker.Add(combatEvent);
            }
        }

        var rows = DpsRowBuilder.Build(tracker.Aggregator.Snapshot(10_000), anonymizer);

        Assert.IsTrue(rows.HasData);
        Assert.IsNotNull(rows.Average);
        Assert.IsTrue(rows.Members.Count > 1);
        Assert.IsTrue(rows.MaxDps > 0);
        Assert.AreEqual(1.0, rows.Members[0].Ratio, 1e-9);
    }

    [TestMethod]
    public void GeneratedLines_MergeOcrSlipsIntoFewerActors()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);
        var parser = new BattleLogParser();
        var tracker = new EncounterTracker();
        var anonymizer = new NameAnonymizer();

        foreach (var record in generator.Advance(60_000))
        {
            foreach (var combatEvent in parser.Parse(record))
            {
                tracker.Add(combatEvent);
            }
        }

        var rows = DpsRowBuilder.Build(tracker.Aggregator.Snapshot(60_000), anonymizer);

        // 8 人分のログしか出していないので、読み違いが混ざっても行は 8 人を超えない。
        Assert.IsTrue(rows.Members.Count <= 8, $"members were {rows.Members.Count}");
        Assert.IsTrue(anonymizer.KnownNames.Count <= 8, $"known names were {anonymizer.KnownNames.Count}");
    }

    [TestMethod]
    public void GeneratedLines_RankingIsArbitraryAndChangesOverTime()
    {
        var generator = new DemoLogGenerator(startMs: 0, intervalMs: 100);
        var parser = new BattleLogParser();
        var tracker = new EncounterTracker();
        var anonymizer = new NameAnonymizer();

        var orders = new List<string>();
        var now = 0L;
        for (var step = 0; step < 6; step++)
        {
            now += 20_000;
            foreach (var record in generator.Advance(now))
            {
                foreach (var combatEvent in parser.Parse(record))
                {
                    tracker.Add(combatEvent);
                }
            }

            var rows = DpsRowBuilder.Build(tracker.Aggregator.Snapshot(now), anonymizer);
            orders.Add(string.Join(",", rows.Members.Select(member => member.Label)));
        }

        // 強さは乱数で決まり、途中で引き直されるので順位は固定ではない。
        Assert.IsTrue(orders.Distinct().Count() > 1, string.Join(" / ", orders));
    }
}
