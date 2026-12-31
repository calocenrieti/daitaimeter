using System.Text;
using Ff14Dps.Capture;

namespace DaitaiMeter.Services;

/// <summary>
/// 起動時に Windows ML を調べ、必要なら推論エンジンをコンパイルしておく。
/// </summary>
/// <remarks>
/// どの実行プロバイダーを使うかは Windows ML の優先順が決めるので、ここでは何も選ばない。
/// 調べた結果は <see cref="Report"/> に残し、設定画面に出す。
/// </remarks>
internal static class OcrStartup
{
    private static readonly object Gate = new();

    private static Task _ready = Task.CompletedTask;
    private static bool _started;
    private static string _report = "GPU を調べています…";

    /// <summary>探索と準備が終わったら完了する。</summary>
    public static Task Ready
    {
        get
        {
            lock (Gate)
            {
                return _ready;
            }
        }
    }

    /// <summary>探索と準備の結果。</summary>
    public static string Report
    {
        get
        {
            lock (Gate)
            {
                return _report;
            }
        }
    }

    /// <summary><see cref="Report"/> が変わったときに上がる。別スレッドから呼ばれる。</summary>
    public static event EventHandler? Changed;

    /// <summary>バックグラウンドで探索を始める。2 回目以降は何もしない。</summary>
    public static void Start()
    {
        lock (Gate)
        {
            if (_started) return;
            _started = true;
            _ready = Task.Run(RunAsync);
        }
    }

    /// <summary>もう一度調べ直す。</summary>
    public static Task Refresh()
    {
        lock (Gate)
        {
            _started = true;
            _report = "GPU を調べています…";
            _ready = Task.Run(RunAsync);
            return _ready;
        }
    }

    private static async Task RunAsync()
    {
        var text = new StringBuilder();
        try
        {
            var (width, height) = FrameSize();
            var modelDirectory = ModelLocator.Resolve();
            if (width <= 0 || height <= 0)
            {
                text.AppendLine("状態: キャプチャ範囲の設定待ち");
            }
            else if (modelDirectory is null)
            {
                text.AppendLine("状態: モデルが見つかりません");
            }
            else
            {
                var warmUp = await Task.Run(() => OcrProbe.WarmUp(
                        modelDirectory,
                        width,
                        height,
                        provider => SetProgress($"状態: 実行プロバイダーをダウンロード中…{Environment.NewLine}EP: {provider}")))
                    .ConfigureAwait(false);
                text.Append(SummarizeWarmUp(warmUp));
            }
        }
        catch (Exception exception)
        {
            text.AppendLine("=== 失敗 ===");
            text.AppendLine(exception.Message);
        }

        lock (Gate)
        {
            _report = text.ToString().TrimEnd();
        }

        Changed?.Invoke(null, EventArgs.Empty);
    }

    private static void SetProgress(string report)
    {
        lock (Gate)
        {
            _report = report;
        }

        Changed?.Invoke(null, EventArgs.Empty);
    }

    private static string SummarizeWarmUp(string report)
    {
        var values = report.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var detector = values.FirstOrDefault(line => line.StartsWith("detector=", StringComparison.Ordinal));
        var recognizer = values.FirstOrDefault(line => line.StartsWith("recognizer=", StringComparison.Ordinal));
        var detectorCache = values.FirstOrDefault(line => line.StartsWith("detector_cache=", StringComparison.Ordinal));
        var recognizerCache = values.FirstOrDefault(line => line.StartsWith("recognizer_cache=", StringComparison.Ordinal));

        if (values.FirstOrDefault() == "failed")
        {
            var reason = values.Skip(1).FirstOrDefault() ?? "準備に失敗しました";
            return $"状態: 準備失敗 ({reason})";
        }

        var provider = detector?[("detector=".Length)..] ?? "不明";
        var secondary = recognizer?[("recognizer=".Length)..] ?? provider;
        var cache = detectorCache?[("detector_cache=".Length)..] ?? "利用状況不明";
        var secondaryCache = recognizerCache?[("recognizer_cache=".Length)..] ?? cache;
        var selected = string.Equals(provider, secondary, StringComparison.Ordinal)
            ? provider
            : $"検出 {provider} / OCR {secondary}";
        var cacheStatus = string.Equals(cache, secondaryCache, StringComparison.Ordinal)
            ? DescribeCache(cache)
            : $"検出 {DescribeCache(cache)} / OCR {DescribeCache(secondaryCache)}";
        return $"状態: 利用可能{Environment.NewLine}EP: {selected}{Environment.NewLine}エンジン: {cacheStatus}";
    }

    private static string DescribeCache(string status) => status switch
    {
        "hit" => "コンパイル済みを利用",
        "compiled" => "新規コンパイル済み",
        "runtime" => "実行時コンパイル",
        _ => "利用状況不明",
    };

    /// <summary>エンジンを組み立てるのに使うフレーム サイズ。分からなければ 0。</summary>
    private static (int Width, int Height) FrameSize()
    {
        var region = AppState.Settings.CaptureRegion;
        return region.IsConfigured ? (region.Width, region.Height) : (0, 0);
    }
}
