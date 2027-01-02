namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class LogRecordReaderTests
{
    private const string FrameLine =
        "{\"type\":\"frame\",\"frame\":60,\"time_ms\":1000,\"logs\":[" +
        "{\"send_id\":3,\"frame_id\":60,\"capture_time_ms\":1000,\"first_seen_ms\":600," +
        "\"text\":\"Ody Baker@Ifritは28890HP回復。\",\"has_timestamp\":false,\"damage_type\":-1," +
        "\"reason\":\"idle\",\"uncertain\":true,\"notes\":[\"ambiguous_wrap\"],\"row_ids\":[9223372036854775829,319]," +
        "\"parent_row_id\":9223372036854775829,\"confidence\":0.852582,\"status\":\"provisional\",\"session_id\":\"replay\"}" +
        "]}";

    [TestMethod]
    public void ParseLine_FrameRecord_MapsAllFields()
    {
        var records = LogRecordReader.ParseLine(FrameLine);

        Assert.AreEqual(1, records.Count);
        var record = records[0];
        Assert.AreEqual(3UL, record.SendId);
        Assert.AreEqual(60UL, record.FrameId);
        Assert.AreEqual(1000L, record.CaptureTimeMs);
        Assert.AreEqual(600L, record.FirstSeenMs);
        Assert.AreEqual("Ody Baker@Ifritは28890HP回復。", record.Text);
        Assert.IsFalse(record.HasTimestamp);
        Assert.AreEqual(-1, record.DamageType);
        Assert.AreEqual("idle", record.Reason);
        Assert.IsTrue(record.Uncertain);
        CollectionAssert.AreEqual(new[] { "ambiguous_wrap" }, record.Notes.ToArray());
        CollectionAssert.AreEqual(new[] { 9223372036854775829UL, 319UL }, record.RowIds.ToArray());
        Assert.AreEqual(9223372036854775829UL, record.ParentRowId);
        Assert.AreEqual(0.852582f, record.Confidence, 1e-6f);
        Assert.AreEqual("provisional", record.Status);
        Assert.AreEqual("replay", record.SessionId);
    }

    [TestMethod]
    public void ParseLine_ReplayMetadata_IsSkipped()
    {
        var records = LogRecordReader.ParseLine("{\"type\": \"replay_metadata\", \"source\": \"sample\"}");

        Assert.AreEqual(0, records.Count);
    }

    [TestMethod]
    public void ParseLine_RecordWithoutLogs_IsSkipped()
    {
        var records = LogRecordReader.ParseLine("{\"type\":\"frame\",\"frame\":1,\"time_ms\":0}");

        Assert.AreEqual(0, records.Count);
    }

    [TestMethod]
    public void ParseLine_FinishRecord_IsRead()
    {
        var records = LogRecordReader.ParseLine(
            "{\"type\":\"finish\",\"frame\":61,\"time_ms\":2000,\"logs\":[{\"send_id\":9,\"text\":\"x\"}]}");

        Assert.AreEqual(1, records.Count);
        Assert.AreEqual(9UL, records[0].SendId);
        Assert.AreEqual("x", records[0].Text);
    }

    [TestMethod]
    public void ParseLine_RecordWithoutFirstSeen_UsesCaptureTimeForCompatibility()
    {
        var records = LogRecordReader.ParseLine(
            "{\"type\":\"frame\",\"logs\":[{\"text\":\"x\",\"capture_time_ms\":1234}]}");

        Assert.AreEqual(1, records.Count);
        Assert.AreEqual(1234L, records[0].FirstSeenMs);
    }

    [TestMethod]
    public void Read_SkipsMalformedLines()
    {
        var jsonl = string.Join(
            "\n",
            "{\"type\": \"replay_metadata\"}",
            "{\"type\":\"frame\",\"logs\":[{\"send_id\":1,\"text\":\"a\"}]}",
            "{\"type\":\"frame\",\"logs\":[{\"send_id\":2,",
            "{\"type\":\"finish\",\"logs\":[{\"send_id\":3,\"text\":\"c\"}]}");

        using var stream = new MemoryStream(System.Text.Encoding.UTF8.GetBytes(jsonl));
        var records = LogRecordReader.Read(stream).ToList();

        CollectionAssert.AreEqual(new[] { 1UL, 3UL }, records.Select(r => r.SendId).ToArray());
    }

    [TestMethod]
    public void ReadFile_SampleReplay_ReturnsAllRecords()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "TestData", "sample_logs.jsonl");

        var records = LogRecordReader.ReadFile(path).ToList();

        Assert.AreEqual(20, records.Count);
        Assert.AreEqual(1UL, records[0].SendId);
        Assert.AreEqual(106UL, records[^1].SendId);
    }
}