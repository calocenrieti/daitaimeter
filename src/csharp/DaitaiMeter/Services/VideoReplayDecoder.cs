using System.Diagnostics;
using System.Text.Json;

namespace DaitaiMeter.Services;

internal sealed record VideoReplayInfo(int Width, int Height, double DurationSeconds);
internal sealed record VideoReplayFrame(byte[] Rgba, long PositionMs, int Index);

internal static class MediaTools
{
    public static string FindFfmpeg()
    {
        var fromPath = Environment.GetEnvironmentVariable("PATH")?
            .Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries)
            .Select(directory => Path.Combine(directory, "ffmpeg.exe"))
            .FirstOrDefault(File.Exists);
        if (fromPath is not null) return fromPath;

        const string known = @"D:\programs\ffmpeg\bin\ffmpeg.exe";
        if (File.Exists(known)) return known;
        throw new FileNotFoundException("ffmpeg.exe がPATHにも既定パスにも見つかりません。", known);
    }

    public static string FindFfprobe()
    {
        var ffmpeg = FindFfmpeg();
        var sibling = Path.Combine(Path.GetDirectoryName(ffmpeg)!, "ffprobe.exe");
        if (File.Exists(sibling)) return sibling;

        var fromPath = Environment.GetEnvironmentVariable("PATH")?
            .Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries)
            .Select(directory => Path.Combine(directory, "ffprobe.exe"))
            .FirstOrDefault(File.Exists);
        if (fromPath is not null) return fromPath;
        throw new FileNotFoundException("ffprobe.exe が見つかりません。FFmpeg一式を同じフォルダーに配置してください。", sibling);
    }
}

internal sealed class VideoReplayDecoder : IDisposable
{
    public const int Fps = 15;

    private readonly Process _process;
    private readonly byte[] _frame;
    private readonly Task<string> _stderr;
    private int _index;

    public VideoReplayDecoder(Process process, VideoReplayInfo info, Task<string> stderr)
    {
        _process = process;
        Info = info;
        _stderr = stderr;
        _frame = GC.AllocateUninitializedArray<byte>(checked(info.Width * info.Height * 4));
    }

    public VideoReplayInfo Info { get; }

    public static VideoReplayInfo Probe(string path)
    {
        if (!File.Exists(path)) throw new FileNotFoundException("動画ファイルが見つかりません。", path);
        var startInfo = new ProcessStartInfo(MediaTools.FindFfprobe())
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        startInfo.ArgumentList.Add("-v");
        startInfo.ArgumentList.Add("error");
        startInfo.ArgumentList.Add("-select_streams");
        startInfo.ArgumentList.Add("v:0");
        startInfo.ArgumentList.Add("-show_entries");
        startInfo.ArgumentList.Add("stream=width,height,duration");
        startInfo.ArgumentList.Add("-show_entries");
        startInfo.ArgumentList.Add("format=duration");
        startInfo.ArgumentList.Add("-of");
        startInfo.ArgumentList.Add("json");
        startInfo.ArgumentList.Add(path);
        using var process = Process.Start(startInfo) ?? throw new InvalidOperationException("ffprobeを起動できませんでした。");
        var json = process.StandardOutput.ReadToEnd();
        var error = process.StandardError.ReadToEnd();
        process.WaitForExit();
        if (process.ExitCode != 0) throw new InvalidOperationException("動画情報を取得できませんでした: " + error.Trim());

        using var document = JsonDocument.Parse(json);
        var stream = document.RootElement.GetProperty("streams")[0];
        var width = stream.GetProperty("width").GetInt32();
        var height = stream.GetProperty("height").GetInt32();
        var durationText = stream.TryGetProperty("duration", out var streamDuration)
            ? streamDuration.GetString()
            : document.RootElement.GetProperty("format").GetProperty("duration").GetString();
        if (!double.TryParse(durationText, System.Globalization.CultureInfo.InvariantCulture, out var duration))
            duration = 0;
        if (width <= 0 || height <= 0 || duration <= 0)
            throw new InvalidOperationException("動画の幅、高さ、再生時間を取得できませんでした。");
        return new VideoReplayInfo(width, height, duration);
    }

    public static VideoReplayDecoder Start(string path)
    {
        var info = Probe(path);
        var startInfo = new ProcessStartInfo(MediaTools.FindFfmpeg())
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        startInfo.ArgumentList.Add("-hide_banner");
        startInfo.ArgumentList.Add("-loglevel");
        startInfo.ArgumentList.Add("error");
        startInfo.ArgumentList.Add("-i");
        startInfo.ArgumentList.Add(path);
        startInfo.ArgumentList.Add("-an");
        startInfo.ArgumentList.Add("-sn");
        startInfo.ArgumentList.Add("-vf");
        startInfo.ArgumentList.Add($"fps={Fps}");
        startInfo.ArgumentList.Add("-f");
        startInfo.ArgumentList.Add("rawvideo");
        startInfo.ArgumentList.Add("-pix_fmt");
        startInfo.ArgumentList.Add("rgba");
        startInfo.ArgumentList.Add("pipe:1");
        var process = Process.Start(startInfo) ?? throw new InvalidOperationException("動画デコード用FFmpegを起動できませんでした。");
        return new VideoReplayDecoder(process, info, process.StandardError.ReadToEndAsync());
    }

    public async Task<VideoReplayFrame?> ReadFrameAsync(CancellationToken token)
    {
        var read = 0;
        try
        {
            while (read < _frame.Length)
            {
                var count = await _process.StandardOutput.BaseStream.ReadAsync(
                    _frame.AsMemory(read, _frame.Length - read), token);
                if (count == 0) break;
                read += count;
            }
        }
        catch (OperationCanceledException)
        {
            throw;
        }

        if (read == 0)
        {
            await _process.WaitForExitAsync(CancellationToken.None);
            if (_process.ExitCode != 0)
            {
                throw new InvalidOperationException("動画デコードに失敗しました: " + (await _stderr).Trim());
            }
            return null;
        }
        if (read != _frame.Length)
        {
            throw new EndOfStreamException("FFmpegから不完全なRGBAフレームを受信しました。");
        }

        var index = _index++;
        return new VideoReplayFrame((byte[])_frame.Clone(), checked(index * 1000L / Fps), index);
    }

    public void Dispose()
    {
        if (!_process.HasExited)
        {
            _process.Kill(entireProcessTree: true);
            _process.WaitForExit();
        }
        _process.Dispose();
    }
}
