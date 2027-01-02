using System.Text;
using System.Text.Json;

namespace Ff14Dps.LogProcessing;

/// <summary>
/// <c>log_worker</c> が書き出す JSONL から <see cref="LogRecord"/> を取り出す。
/// </summary>
/// <remarks>
/// 1 行 1 JSON のストリームで、<c>type</c> が <c>frame</c> または <c>finish</c> の
/// レコードだけが <c>logs</c> 配列を持つ。それ以外 (<c>replay_metadata</c> など) は読み飛ばす。
/// </remarks>
public static class LogRecordReader
{
    /// <summary>JSONL ファイルを読み、確定ログを出現順に返す。</summary>
    public static IEnumerable<LogRecord> ReadFile(string path)
    {
        using var stream = File.OpenRead(path);
        foreach (var record in Read(stream))
        {
            yield return record;
        }
    }

    /// <summary>JSONL のストリームを読み、確定ログを出現順に返す。</summary>
    public static IEnumerable<LogRecord> Read(Stream stream)
    {
        using var reader = new StreamReader(stream, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
        while (reader.ReadLine() is { } line)
        {
            if (line.Length == 0)
            {
                continue;
            }

            IReadOnlyList<LogRecord> records;
            try
            {
                records = ParseLine(line);
            }
            catch (JsonException)
            {
                // 途中で切れた行は捨てる。件数は呼び出し側で数えられないため、
                // ここでは黙って読み飛ばす (JSONL は追記中のファイルでも読める)。
                continue;
            }

            foreach (var record in records)
            {
                yield return record;
            }
        }
    }

    /// <summary>
    /// <c>CapturePollLogs</c> が返したネイティブ構造体を <see cref="LogRecord"/> に変換する。
    /// </summary>
    /// <remarks>
    /// JSON を経由しない経路。DLL から直接受け取るときはこちらを使う。
    /// </remarks>
    public static LogRecord FromNative(in NativeLogRecord native) => NativeLogRecord.ToLogRecord(native);

    /// <summary>
    /// <see cref="LogRecord"/> を <c>CapturePushLogs</c> に渡せるネイティブ構造体に変換する。
    /// </summary>
    public static NativeLogRecord ToNative(LogRecord record)
    {
        NativeLogRecord.FromLogRecord(record, out var native);
        return native;
    }

    /// <summary>JSONL の 1 行を解析し、含まれる確定ログを返す。</summary>
    public static IReadOnlyList<LogRecord> ParseLine(string json)
    {
        using var document = JsonDocument.Parse(json);
        var root = document.RootElement;
        if (root.ValueKind != JsonValueKind.Object)
        {
            return Array.Empty<LogRecord>();
        }

        if (!root.TryGetProperty("type", out var typeElement) ||
            typeElement.ValueKind != JsonValueKind.String)
        {
            return Array.Empty<LogRecord>();
        }

        var type = typeElement.GetString();
        if (type is not ("frame" or "finish"))
        {
            return Array.Empty<LogRecord>();
        }

        if (!root.TryGetProperty("logs", out var logs) || logs.ValueKind != JsonValueKind.Array)
        {
            return Array.Empty<LogRecord>();
        }

        var result = new List<LogRecord>(logs.GetArrayLength());
        foreach (var element in logs.EnumerateArray())
        {
            if (element.ValueKind == JsonValueKind.Object)
            {
                result.Add(ToRecord(element));
            }
        }

        return result;
    }

    private static LogRecord ToRecord(JsonElement element) => new()
    {
        SendId = GetUInt64(element, "send_id"),
        FrameId = GetUInt64(element, "frame_id"),
        CaptureTimeMs = GetInt64(element, "capture_time_ms"),
        FirstSeenMs = element.TryGetProperty("first_seen_ms", out _)
            ? GetInt64(element, "first_seen_ms")
            : GetInt64(element, "capture_time_ms"),
        Text = GetString(element, "text"),
        HasTimestamp = GetBool(element, "has_timestamp"),
        DamageType = (int)GetInt64(element, "damage_type", -1),
        Reason = GetString(element, "reason"),
        Uncertain = GetBool(element, "uncertain"),
        Notes = GetStringArray(element, "notes"),
        RowIds = GetUInt64Array(element, "row_ids"),
        ParentRowId = GetUInt64(element, "parent_row_id"),
        Confidence = (float)GetDouble(element, "confidence"),
        Status = GetString(element, "status"),
        SessionId = GetString(element, "session_id"),
        DiagnosticJson = GetString(element, "diagnostic_json"),
    };

    private static string GetString(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String
            ? value.GetString() ?? string.Empty
            : string.Empty;

    private static bool GetBool(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) &&
        value.ValueKind is JsonValueKind.True or JsonValueKind.False &&
        value.GetBoolean();

    private static long GetInt64(JsonElement element, string name, long fallback = 0) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number &&
        value.TryGetInt64(out var number)
            ? number
            : fallback;

    private static ulong GetUInt64(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number &&
        value.TryGetUInt64(out var number)
            ? number
            : 0UL;

    private static double GetDouble(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number &&
        value.TryGetDouble(out var number)
            ? number
            : 0.0;

    private static IReadOnlyList<string> GetStringArray(JsonElement element, string name)
    {
        if (!element.TryGetProperty(name, out var value) || value.ValueKind != JsonValueKind.Array)
        {
            return Array.Empty<string>();
        }

        var result = new List<string>(value.GetArrayLength());
        foreach (var item in value.EnumerateArray())
        {
            if (item.ValueKind == JsonValueKind.String)
            {
                result.Add(item.GetString() ?? string.Empty);
            }
        }

        return result;
    }

    private static IReadOnlyList<ulong> GetUInt64Array(JsonElement element, string name)
    {
        if (!element.TryGetProperty(name, out var value) || value.ValueKind != JsonValueKind.Array)
        {
            return Array.Empty<ulong>();
        }

        var result = new List<ulong>(value.GetArrayLength());
        foreach (var item in value.EnumerateArray())
        {
            if (item.ValueKind == JsonValueKind.Number && item.TryGetUInt64(out var number))
            {
                result.Add(number);
            }
        }

        return result;
    }
}