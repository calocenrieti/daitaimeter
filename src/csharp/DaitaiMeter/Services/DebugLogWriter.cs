using System.Text.Json;
using System.Text.Json.Nodes;
using DaitaiMeter.Core;
using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Services;

/// <summary>デバッグ用のログを計測セッションごとに JSONL で保存する。</summary>
internal sealed class DebugLogWriter : IDisposable
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = false,
    };

    private readonly StreamWriter? _rawWriter;
    private readonly StreamWriter? _dpsWriter;

    private DebugLogWriter(AppSettings settings, string sessionPath)
    {
        SessionDirectory = sessionPath;
        RawLogPath = Path.Combine(sessionPath, "raw-log.jsonl");
        Directory.CreateDirectory(DebugDirectory);
        if (settings.SaveRawLogs || settings.SaveDebugVideo)
        {
            _rawWriter = CreateWriter(RawLogPath);
        }

        if (settings.SaveDpsCalculationText)
        {
            _dpsWriter = CreateWriter(Path.Combine(sessionPath, "dps-input.jsonl"));
        }
    }

    /// <summary>デバッグログを保存する既定ディレクトリ。</summary>
    public static string DebugDirectory => Path.Combine(SettingsStore.DefaultDirectory, "debug-logs");

    /// <summary>今回の計測セッションのディレクトリ。</summary>
    public string SessionDirectory { get; }

    /// <summary>今回のraw logファイル。</summary>
    public string RawLogPath { get; }

    /// <summary>フレーム別YOLO/OCR診断ファイル。</summary>
    public string FrameLogPath => Path.Combine(SessionDirectory, "frames.jsonl");

    /// <summary>有効な設定がある場合だけライターを作る。</summary>
    public static DebugLogWriter? Create(AppSettings settings, bool demo, bool replay = false)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (!settings.SaveRawLogs && !settings.SaveDpsCalculationText && !settings.SaveDebugVideo)
        {
            return null;
        }

        var timestamp = DateTimeOffset.Now.ToString("yyyyMMdd-HHmmss-fff");
        var kind = demo ? "demo" : replay ? "replay" : "capture";
        var sessionPath = Path.Combine(DebugDirectory, $"{timestamp}-{kind}-{Guid.NewGuid():N}");
        return new DebugLogWriter(settings, sessionPath);
    }

    /// <summary>OCR 後の確定ログを保存する。</summary>
    public void WriteRaw(LogRecord record)
    {
        if (_rawWriter is null)
        {
            return;
        }

        var node = JsonSerializer.SerializeToNode(record, JsonOptions)!.AsObject();
        node.Remove("diagnosticJson");
        if (!string.IsNullOrEmpty(record.DiagnosticJson))
        {
            try
            {
                node["diagnostics"] = JsonNode.Parse(record.DiagnosticJson);
            }
            catch (JsonException exception)
            {
                node["diagnosticsError"] = exception.Message;
                node["diagnosticsRaw"] = record.DiagnosticJson;
            }
        }

        _rawWriter.WriteLine(node.ToJsonString(JsonOptions));
    }

    /// <summary>DPS 集計に渡すダメージイベントを保存する。</summary>
    public void WriteDpsInput(CombatEvent combatEvent)
    {
        if (_dpsWriter is null || combatEvent.Type != CombatEventType.Damage)
        {
            return;
        }

        _dpsWriter.WriteLine(JsonSerializer.Serialize(combatEvent, JsonOptions));
    }

    /// <inheritdoc />
    public void Dispose()
    {
        _rawWriter?.Dispose();
        _dpsWriter?.Dispose();
    }

    private static StreamWriter CreateWriter(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        return new StreamWriter(path, append: false, new System.Text.UTF8Encoding(false))
        {
            AutoFlush = true,
        };
    }
}
