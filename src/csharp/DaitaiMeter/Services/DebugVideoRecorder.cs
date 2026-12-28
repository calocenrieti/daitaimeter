using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using DaitaiMeter.Core;

namespace DaitaiMeter.Services;

/// <summary>Debug 計測中のゲーム領域を FFmpeg で録画し、OCR 診断を焼き込む。</summary>
internal sealed class DebugVideoRecorder : IDisposable
{
    private const int RecordingFps = 15;
    private readonly Process _captureProcess;
    private readonly string _ffmpegPath;
    private readonly string _capturePath;
    private readonly string _yoloPath;
    private readonly string _ocrPath;
    private readonly string _yoloSubtitlePath;
    private readonly string _ocrSubtitlePath;
    private readonly string _frameLogPath;
    private readonly long _startedAtMs;
    private readonly int _width;
    private readonly int _height;

    private DebugVideoRecorder(
        Process captureProcess,
        string ffmpegPath,
        string capturePath,
        string yoloPath,
        string ocrPath,
        string yoloSubtitlePath,
        string ocrSubtitlePath,
        string frameLogPath,
        long startedAtMs,
        int width,
        int height)
    {
        _captureProcess = captureProcess;
        _ffmpegPath = ffmpegPath;
        _capturePath = capturePath;
        _yoloPath = yoloPath;
        _ocrPath = ocrPath;
        _yoloSubtitlePath = yoloSubtitlePath;
        _ocrSubtitlePath = ocrSubtitlePath;
        _frameLogPath = frameLogPath;
        _startedAtMs = startedAtMs;
        _width = width;
        _height = height;
    }

    /// <summary>録画を開始する。</summary>
    public static DebugVideoRecorder Start(
        IntPtr targetWindow,
        AppSettings settings,
        string sessionDirectory,
        string frameLogPath,
        long startedAtMs)
    {
        if (!ClientToScreen(targetWindow, out var origin) || !GetClientRect(targetWindow, out var client))
        {
            throw new InvalidOperationException("録画対象ウィンドウの座標を取得できませんでした。");
        }

        var region = settings.CaptureRegion;
        var width = region.IsConfigured ? region.Width : client.Right - client.Left;
        var height = region.IsConfigured ? region.Height : client.Bottom - client.Top;
        if (width <= 0 || height <= 0)
        {
            throw new InvalidOperationException("録画対象の幅または高さが0です。");
        }

        var ffmpeg = MediaTools.FindFfmpeg();
        Directory.CreateDirectory(sessionDirectory);
        var capturePath = Path.Combine(sessionDirectory, "capture.mp4");
        var yoloPath = Path.Combine(sessionDirectory, "capture-yolo.mp4");
        var ocrPath = Path.Combine(sessionDirectory, "capture-ocr.mp4");
        var yoloSubtitlePath = Path.Combine(sessionDirectory, "capture-yolo.ass");
        var ocrSubtitlePath = Path.Combine(sessionDirectory, "capture-ocr.ass");

        var startInfo = new ProcessStartInfo(ffmpeg)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardInput = true,
            RedirectStandardError = true,
        };
        startInfo.ArgumentList.Add("-hide_banner");
        startInfo.ArgumentList.Add("-loglevel");
        startInfo.ArgumentList.Add("error");
        startInfo.ArgumentList.Add("-f");
        startInfo.ArgumentList.Add("gdigrab");
        startInfo.ArgumentList.Add("-framerate");
        startInfo.ArgumentList.Add(RecordingFps.ToString());
        startInfo.ArgumentList.Add("-draw_mouse");
        startInfo.ArgumentList.Add("0");
        startInfo.ArgumentList.Add("-offset_x");
        startInfo.ArgumentList.Add((origin.X + region.X).ToString());
        startInfo.ArgumentList.Add("-offset_y");
        startInfo.ArgumentList.Add((origin.Y + region.Y).ToString());
        startInfo.ArgumentList.Add("-video_size");
        startInfo.ArgumentList.Add($"{width}x{height}");
        startInfo.ArgumentList.Add("-i");
        startInfo.ArgumentList.Add("desktop");
        startInfo.ArgumentList.Add("-vf");
        startInfo.ArgumentList.Add("pad=ceil(iw/2)*2:ceil(ih/2)*2");
        startInfo.ArgumentList.Add("-c:v");
        startInfo.ArgumentList.Add("libopenh264");
        startInfo.ArgumentList.Add("-b:v");
        startInfo.ArgumentList.Add("8M");
        startInfo.ArgumentList.Add("-pix_fmt");
        startInfo.ArgumentList.Add("yuv420p");
        startInfo.ArgumentList.Add("-y");
        startInfo.ArgumentList.Add(capturePath);

        var process = Process.Start(startInfo) ?? throw new InvalidOperationException("FFmpegを起動できませんでした。");
        if (process.WaitForExit(500))
        {
            var error = process.StandardError.ReadToEnd().Trim();
            process.Dispose();
            throw new InvalidOperationException("FFmpeg録画を開始できませんでした: " + error);
        }

        return new DebugVideoRecorder(
            process,
            ffmpeg,
            capturePath,
            yoloPath,
            ocrPath,
            yoloSubtitlePath,
            ocrSubtitlePath,
            frameLogPath,
            startedAtMs,
            width,
            height);
    }

    /// <summary>録画を閉じ、raw logから注釈動画を生成する。</summary>
    public void Finish()
    {
        StopCapture();
        if (!File.Exists(_capturePath))
        {
            throw new InvalidOperationException("FFmpegが元キャプチャ動画を作成しませんでした。");
        }

        CreateSubtitles();
        CreateAnnotatedVideo(_yoloSubtitlePath, _yoloPath, "YOLO");
        CreateAnnotatedVideo(_ocrSubtitlePath, _ocrPath, "OCR");
    }

    /// <inheritdoc />
    public void Dispose()
    {
        if (!_captureProcess.HasExited)
        {
            StopCapture();
        }

        _captureProcess.Dispose();
    }

    private void StopCapture()
    {
        if (!_captureProcess.HasExited)
        {
            try
            {
                _captureProcess.StandardInput.WriteLine("q");
                _captureProcess.StandardInput.Close();
            }
            catch (IOException)
            {
            }

            if (!_captureProcess.WaitForExit(10_000))
            {
                _captureProcess.Kill();
                _captureProcess.WaitForExit();
            }
        }

        if (_captureProcess.ExitCode != 0)
        {
            var error = _captureProcess.StandardError.ReadToEnd().Trim();
            throw new InvalidOperationException("FFmpeg録画に失敗しました: " + error);
        }
    }

    private void CreateSubtitles()
    {
        using var yoloWriter = CreateSubtitleWriter(_yoloSubtitlePath);
        using var ocrWriter = CreateSubtitleWriter(_ocrSubtitlePath);
        if (!File.Exists(_frameLogPath))
        {
            return;
        }

        foreach (var line in File.ReadLines(_frameLogPath))
        {
            using var document = JsonDocument.Parse(line);
            var root = document.RootElement;
            var frameMs = root.TryGetProperty("timeMs", out var timeMs) ? timeMs.GetInt64() : _startedAtMs;
            var startSeconds = Math.Max(0, (frameMs - _startedAtMs) / 1000.0 - 0.03);
            var timing = $"{FormatAssTime(startSeconds)},{FormatAssTime(startSeconds + 1.0 / RecordingFps)}";

            if (root.TryGetProperty("yolo", out var yoloItems) && yoloItems.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in yoloItems.EnumerateArray())
                {
                    if (!TryGetBox(item, out var box)) continue;
                    var confidence = GetFloat(item, "confidence");
                    if (confidence <= 0.1f) continue;
                    var classId = item.TryGetProperty("classId", out var id) ? id.GetInt32() : -1;
                    WriteAnnotation(yoloWriter, box.X1, box.Y1, box.X2 - box.X1, box.Y2 - box.Y1, timing,
                        confidence >= 0.15 ? "&H0000FF00" : "&H0000FFFF",
                        $"YOLO C{classId} {confidence:0.000}");
                }
            }

            if (root.TryGetProperty("ocr", out var ocrItems) && ocrItems.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in ocrItems.EnumerateArray())
                {
                    var kind = item.TryGetProperty("kind", out var kindElement) ? kindElement.GetInt32() : -1;
                    if (kind != 0 || !TryGetBox(item, out var box)) continue;
                    var confidence = GetFloat(item, "ocrConfidence");
                    var trackingId = item.TryGetProperty("trackingId", out var id) ? id.GetUInt64() : 0;
                    var text = item.TryGetProperty("text", out var textElement) ? textElement.GetString() ?? string.Empty : string.Empty;
                    WriteAnnotation(ocrWriter, box.X1, box.Y1, box.X2 - box.X1, box.Y2 - box.Y1, timing,
                        confidence >= 0.7 ? "&H0000FF00" : "&H0000FFFF",
                        $"OCR #{trackingId} {confidence:0.00}  {(text.Length == 0 ? "[?]" : text)}");
                }
            }
        }
    }

    private void WriteAnnotation(
        StreamWriter writer,
        float x,
        float y,
        float width,
        float height,
        string timing,
        string color,
        string label)
    {
        var frame = $"{{\\an7\\pos({x:0.###},{y:0.###})\\p1\\1a&HFF&\\bord2\\3c{color}}}" +
            $"m 0 0 l {width:0.###} 0 l {width:0.###} {height:0.###} l 0 {height:0.###} l 0 0{{\\p0}}";
        writer.WriteLine($"Dialogue: 0,{timing},Debug,,0,0,0,,{frame}");
        writer.WriteLine($"Dialogue: 1,{timing},Debug,,0,0,0,,{{\\an7\\pos({x:0.###},{Math.Max(0, y - 16):0.###})\\c&H00FFFF&}}{EscapeAss(label)}");
    }

    private StreamWriter CreateSubtitleWriter(string path)
    {
        var writer = new StreamWriter(path, false, new UTF8Encoding(false));
        writer.WriteLine("[Script Info]");
        writer.WriteLine("ScriptType: v4.00+");
        writer.WriteLine($"PlayResX: {_width}");
        writer.WriteLine($"PlayResY: {_height}");
        writer.WriteLine("ScaledBorderAndShadow: yes");
        writer.WriteLine();
        writer.WriteLine("[V4+ Styles]");
        writer.WriteLine("Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding");
        writer.WriteLine("Style: Debug,Consolas,13,&H00FFFFFF,&H00FFFFFF,&H00000000,&HC0000000,-1,0,0,0,100,100,0,0,1,1,1,7,0,0,0,1");
        writer.WriteLine();
        writer.WriteLine("[Events]");
        writer.WriteLine("Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text");
        return writer;
    }

    private void CreateAnnotatedVideo(string subtitlePath, string outputPath, string kind)
    {
        var process = Process.Start(new ProcessStartInfo(_ffmpegPath)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardError = true,
            ArgumentList =
            {
                "-hide_banner", "-loglevel", "error", "-i", _capturePath,
                "-vf", $"ass='{EscapeFilterPath(subtitlePath)}'",
                "-c:v", "libopenh264", "-b:v", "8M",
                "-pix_fmt", "yuv420p", "-y", outputPath,
            },
        }) ?? throw new InvalidOperationException($"{kind}注釈動画用のFFmpegを起動できませんでした。");
        var error = process.StandardError.ReadToEnd();
        process.WaitForExit();
        if (process.ExitCode != 0)
        {
            throw new InvalidOperationException($"{kind}注釈動画の生成に失敗しました: " + error.Trim());
        }
    }

    private static bool TryGetBox(JsonElement element, out DebugBox box)
    {
        box = default;
        if (!element.TryGetProperty("box", out var value) || value.ValueKind != JsonValueKind.Array || value.GetArrayLength() != 4)
        {
            return false;
        }

        box = new DebugBox(
            value[0].GetSingle(),
            value[1].GetSingle(),
            value[2].GetSingle(),
            value[3].GetSingle());
        return true;
    }

    private static float GetFloat(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.TryGetSingle(out var result) ? result : 0;

    private readonly record struct DebugBox(float X1, float Y1, float X2, float Y2);

    private static string FormatAssTime(double seconds)
    {
        var duration = TimeSpan.FromSeconds(seconds);
        return $"{duration.Hours:0}:{duration.Minutes:00}:{duration.Seconds:00}.{duration.Milliseconds / 10:00}";
    }

    private static string EscapeAss(string value) => value
        .Replace("\\", "\\\\", StringComparison.Ordinal)
        .Replace("{", "\\{", StringComparison.Ordinal)
        .Replace("}", "\\}", StringComparison.Ordinal)
        .Replace("\r", string.Empty, StringComparison.Ordinal)
        .Replace("\n", "\\N", StringComparison.Ordinal);

    private static string EscapeFilterPath(string path) => path
        .Replace("\\", "/", StringComparison.Ordinal)
        .Replace(":", "\\:", StringComparison.Ordinal)
        .Replace("'", "\\'", StringComparison.Ordinal);

    [DllImport("user32.dll")]
    private static extern bool GetClientRect(IntPtr hWnd, out NativeRect rect);

    [DllImport("user32.dll")]
    private static extern bool ClientToScreen(IntPtr hWnd, out NativePoint point);

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeRect
    {
        public int Left, Top, Right, Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct NativePoint
    {
        public int X, Y;
    }
}
