namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed unsafe class NativeLogRecordTests
{
    [TestMethod]
    public void Size_MatchesCaptureLogRecordLayout()
    {
        // 既存 1488 バイト + diagnostic_length 4 + diagnostics 8192 + 末尾の配置合わせ。
        Assert.AreEqual(9688, sizeof(NativeLogRecord));
    }

    [TestMethod]
    public void RoundTrip_PreservesScalarFields()
    {
        var source = new LogRecord
        {
            SendId = 42,
            FrameId = 7,
            CaptureTimeMs = 1_700_000_000_123,
            FirstSeenMs = 1_700_000_000_000,
            HasTimestamp = true,
            DamageType = 2,
            Reason = "idle",
            Uncertain = true,
            ParentRowId = 9,
            Confidence = 0.875f,
            Status = "committed",
            DiagnosticJson = "[{\"kind\":0,\"yoloConfidence\":0.91}]",
        };

        NativeLogRecord.FromLogRecord(source, out var native);
        var restored = NativeLogRecord.ToLogRecord(native);

        Assert.AreEqual(42UL, restored.SendId);
        Assert.AreEqual(7UL, restored.FrameId);
        Assert.AreEqual(1_700_000_000_123L, restored.CaptureTimeMs);
        Assert.AreEqual(1_700_000_000_000L, restored.FirstSeenMs);
        Assert.IsTrue(restored.HasTimestamp);
        Assert.AreEqual(2, restored.DamageType);
        Assert.AreEqual("idle", restored.Reason);
        Assert.IsTrue(restored.Uncertain);
        Assert.AreEqual(9UL, restored.ParentRowId);
        Assert.AreEqual(0.875f, restored.Confidence);
        Assert.AreEqual("committed", restored.Status);
        Assert.AreEqual(source.DiagnosticJson, restored.DiagnosticJson);
    }

    [TestMethod]
    public void RoundTrip_PreservesUtf8Text()
    {
        var source = new LogRecord
        {
            Text = "カロセン・リエティ [PHYS] 12345",
            SessionId = "session-1",
        };

        NativeLogRecord.FromLogRecord(source, out var native);
        var restored = NativeLogRecord.ToLogRecord(native);

        Assert.AreEqual(source.Text, restored.Text);
        Assert.AreEqual("session-1", restored.SessionId);
    }

    [TestMethod]
    public void RoundTrip_PreservesNotesAndRowIds()
    {
        var source = new LogRecord
        {
            Notes = ["low_confidence", "ambiguous_wrap"],
            RowIds = [11UL, 12UL, 13UL],
        };

        NativeLogRecord.FromLogRecord(source, out var native);
        var restored = NativeLogRecord.ToLogRecord(native);

        CollectionAssert.AreEqual(new[] { "low_confidence", "ambiguous_wrap" }, restored.Notes.ToArray());
        CollectionAssert.AreEqual(new[] { 11UL, 12UL, 13UL }, restored.RowIds.ToArray());
    }

    [TestMethod]
    public void FromLogRecord_TruncatesLongTextButKeepsOriginalLength()
    {
        var text = new string('あ', NativeLogRecord.TextCapacity);
        var source = new LogRecord { Text = text };

        NativeLogRecord.FromLogRecord(source, out var native);

        // UTF-8 で 3 バイト/文字なので、1023 バイトに収まる 341 文字だけが残る。
        Assert.AreEqual((uint)(text.Length * 3), native.TextLength);
        var restored = NativeLogRecord.ToLogRecord(native);
        Assert.AreEqual(new string('あ', 341), restored.Text);
    }

    [TestMethod]
    public void FromLogRecord_ClampsNotesAndRowIdsToCapacity()
    {
        var source = new LogRecord
        {
            Notes = Enumerable.Range(0, NativeLogRecord.NoteCount + 2).Select(i => $"n{i}").ToArray(),
            RowIds = Enumerable.Range(0, NativeLogRecord.RowIdCapacity + 2).Select(i => (ulong)i).ToArray(),
        };

        NativeLogRecord.FromLogRecord(source, out var native);

        Assert.AreEqual((uint)NativeLogRecord.NoteCount, native.NoteCountValue);
        Assert.AreEqual((uint)NativeLogRecord.RowIdCapacity, native.RowIdCount);
    }

    [TestMethod]
    public void ReasonAndStatus_MapToNativeValues()
    {
        Assert.AreEqual(0, NativeLogRecord.ReasonToNative("scrolled_off"));
        Assert.AreEqual(1, NativeLogRecord.ReasonToNative("idle"));
        Assert.AreEqual(2, NativeLogRecord.ReasonToNative("eof"));
        Assert.AreEqual(0, NativeLogRecord.ReasonToNative(null));

        Assert.AreEqual("scrolled_off", NativeLogRecord.ReasonFromNative(0));
        Assert.AreEqual("idle", NativeLogRecord.ReasonFromNative(1));
        Assert.AreEqual("eof", NativeLogRecord.ReasonFromNative(2));
        Assert.AreEqual("scrolled_off", NativeLogRecord.ReasonFromNative(99));

        Assert.AreEqual(0, NativeLogRecord.StatusToNative("provisional"));
        Assert.AreEqual(1, NativeLogRecord.StatusToNative("committed"));
        Assert.AreEqual(2, NativeLogRecord.StatusToNative("sent"));

        Assert.AreEqual("provisional", NativeLogRecord.StatusFromNative(0));
        Assert.AreEqual("committed", NativeLogRecord.StatusFromNative(1));
        Assert.AreEqual("sent", NativeLogRecord.StatusFromNative(2));
        Assert.AreEqual("provisional", NativeLogRecord.StatusFromNative(-1));
    }
}
