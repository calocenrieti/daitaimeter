namespace Ff14Dps.LogProcessing.Tests;

/// <summary>
/// 実際の <c>log_worker</c> 出力から抜き出した行をまとめて通す結合テスト。
/// 個々の表記揺れは <see cref="BattleLogParserTests"/> が見るので、
/// ここでは「取りこぼさずに数えられているか」だけを確認する。
/// </summary>
[TestClass]
public sealed class SampleReplayTests
{
    private static string SamplePath => Path.Combine(AppContext.BaseDirectory, "TestData", "sample_logs.jsonl");

    [TestMethod]
    public void SampleReplay_ProducesExpectedEventMix()
    {
        var parser = new BattleLogParser();
        var aggregator = new DpsAggregator();
        var unparsed = 0;

        foreach (var record in LogRecordReader.ReadFile(SamplePath))
        {
            var result = parser.ParseDetailed(record);
            if (result.Kind == LogLineKind.Unparsed)
            {
                unparsed++;
            }

            aggregator.AddRange(result.Events);
        }

        Assert.AreEqual(22, aggregator.EventCount);
        Assert.AreEqual(9, aggregator.DamageCount);
        Assert.AreEqual(1, unparsed);
        Assert.AreEqual(5, parser.ActionDeclarationCount);
    }

    [TestMethod]
    public void SampleReplay_AggregatesDamagePerActor()
    {
        var parser = new BattleLogParser();
        var aggregator = new DpsAggregator();

        foreach (var record in LogRecordReader.ReadFile(SamplePath))
        {
            aggregator.AddRange(parser.Parse(record));
        }

        var snapshot = aggregator.Snapshot();

        Assert.AreEqual(237637L, snapshot.TotalDamage);
        Assert.AreEqual(2, snapshot.Actors.Count);
        Assert.AreEqual("Calm Vincent", snapshot.Actors[0].Name);
        Assert.AreEqual("Ultima", snapshot.Actors[0].World);
        Assert.AreEqual("Calm Vincent@Ultima", snapshot.Actors[0].DisplayName);
        Assert.AreEqual(142732L, snapshot.Actors[0].Damage);
        Assert.AreEqual("Calocen Rieti", snapshot.Actors[1].Name);
        Assert.IsNull(snapshot.Actors[1].World);
        Assert.AreEqual(94905L, snapshot.Actors[1].Damage);
        Assert.AreEqual(0, aggregator.UnknownSourceCount);
    }

    [TestMethod]
    public void SampleReplay_KeepsUncertainFlagFromRecord()
    {
        var parser = new BattleLogParser();
        var uncertainEvents = 0;

        foreach (var record in LogRecordReader.ReadFile(SamplePath))
        {
            uncertainEvents += parser.Parse(record).Count(e => e.Uncertain);
        }

        Assert.AreEqual(0, uncertainEvents);
    }
}