using System.Runtime.InteropServices;
using Ff14Dps.LogProcessing;
using Microsoft.Win32.SafeHandles;

namespace Ff14Dps.Capture;

/// <summary>キャプチャする矩形 (ウィンドウ座標)。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct CaptureRect
{
    public int X, Y, Width, Height;
}

/// <summary>キャプチャ対象のウィンドウ。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct CaptureWindow
{
    public IntPtr Hwnd;
    public uint ProcessId;
}

/// <summary>Win32 の <c>LUID</c>。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct NativeLuid
{
    public uint LowPart;
    public int HighPart;
}

/// <summary><c>src/capture/capture_api.h</c> の <c>CaptureStatus</c> と同じ配置。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct CaptureStatus
{
    public uint Running;
    public int Error;
    public ulong FramesReceived, FramesReplaced;
    public int ContentWidth, ContentHeight;

    /// <summary>確定済みで、まだ取り出されていないログの件数。</summary>
    public ulong LogsPending;

    /// <summary>キューがあふれて捨てたログの件数。0 以外なら合計は不完全。</summary>
    public ulong LogsDropped;

    /// <summary>キャプチャ デバイスが動いているアダプタ。フレームが来るまでは無効。</summary>
    public NativeLuid AdapterLuid;
}

/// <summary><c>src/capture/capture_api.h</c> の <c>CaptureFrameInfo</c> と同じ配置。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct CaptureFrameInfo
{
    public ulong Sequence;
    public long SystemRelativeTime100Ns;
    public uint Width, Height, DxgiFormat;
    public NativeLuid AdapterLuid;
}

/// <summary><c>src/capture/capture_api.h</c> の <c>CaptureOcrConfig</c> と同じ配置。</summary>
[StructLayout(LayoutKind.Sequential)]
public struct CaptureOcrConfig
{
    /// <summary><c>best_fp16.onnx</c> と OCR モデルが入っているディレクトリ。</summary>
    [MarshalAs(UnmanagedType.LPWStr)]
    public string? ModelDirectory;

    /// <summary>0 なら CPU だけで動かす。</summary>
    public uint Gpu;

    /// <summary>0 なら検出が GPU でも OCR は CPU で動かす。</summary>
    public uint GpuOcr;

    /// <summary>0 なら動的バッチ。</summary>
    public uint OcrBatch;

    /// <summary>YOLO bbox の外側をOCRへ渡すときに広げるピクセル数。</summary>
    public uint OcrCropMargin;

    /// <summary><c>null</c> または <c>"auto"</c> で Windows ML のカタログ順。</summary>
    [MarshalAs(UnmanagedType.LPStr)]
    public string? EpPolicy;

    /// <summary>Debug用のフレーム別YOLO/OCR診断JSONL出力先。</summary>
    [MarshalAs(UnmanagedType.LPWStr)]
    public string? DebugFrameLogPath;
}

/// <summary>
/// <c>ff14dpsdll.dll</c> のキャプチャ API を呼び出す。
/// </summary>
/// <remarks>
/// DLL とアプリのアーキテクチャ (x64 / x86) を一致させ、DLL を実行ファイルから
/// 読み込める場所に置いておく必要がある。
/// </remarks>
public sealed class CaptureClient : IDisposable
{
    private const string Dll = "ff14dpsdll.dll";

    private readonly CaptureHandle handle;

    private sealed class CaptureHandle : SafeHandleZeroOrMinusOneIsInvalid
    {
        public CaptureHandle() : base(true) { }

        protected override bool ReleaseHandle() => CaptureDestroy(handle) >= 0;
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureCreate(out CaptureHandle session);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureDestroy(IntPtr session);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureStart(CaptureHandle session, IntPtr window, CaptureRect rect);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureStop(CaptureHandle session);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureSetFrameRate(CaptureHandle session, uint framesPerSecond);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureGetStatus(CaptureHandle session, out CaptureStatus status);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureEnumerateWindows([Out] CaptureWindow[]? windows, uint capacity, out uint count);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CapturePollLogs(CaptureHandle session, [Out] NativeLogRecord[]? records, uint capacity, out uint count);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CapturePushLogs(CaptureHandle session, [In] NativeLogRecord[]? records, uint count, out uint pushed);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureCreateOcr(CaptureHandle session, in CaptureOcrConfig config, out OcrHandle ocr);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureCreateReplayOcr(CaptureHandle session, in CaptureOcrConfig config,
        uint width, uint height, out OcrHandle ocr);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureProcessFrame(OcrHandle ocr, out uint logsPushed);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureProcessRgbaFrame(OcrHandle ocr, IntPtr rgba, uint width,
        uint height, uint rowStride, ulong timeMs, out uint logsPushed);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureFlushOcr(OcrHandle ocr, out uint logsPushed);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureFinishOcr(OcrHandle ocr, out uint logsPushed);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureDestroyOcr(IntPtr ocr);

    internal static int DestroyOcr(IntPtr ocr) => CaptureDestroyOcr(ocr);

    /// <summary>セッションを作る。</summary>
    public CaptureClient() => Marshal.ThrowExceptionForHR(CaptureCreate(out handle));

    /// <summary>ネイティブのセッション ハンドル。<see cref="NativeLogSource"/> に渡す。</summary>
    public IntPtr Handle => handle.DangerousGetHandle();

    /// <summary><c>ffxiv_dx11.exe</c> の表示中のトップレベル ウィンドウを列挙する。</summary>
    public static CaptureWindow[] GetWindows()
    {
        for (int attempt = 0; attempt < 3; attempt++)
        {
            Marshal.ThrowExceptionForHR(CaptureEnumerateWindows(null, 0, out uint count));
            if (count == 0) return Array.Empty<CaptureWindow>();
            var windows = new CaptureWindow[checked((int)count)];
            int hr = CaptureEnumerateWindows(windows, count, out uint actual);
            if (hr == unchecked((int)0x8007007A)) continue;
            Marshal.ThrowExceptionForHR(hr);
            Array.Resize(ref windows, checked((int)actual));
            return windows;
        }
        throw new InvalidOperationException("The FF14 window list changed repeatedly; retry the operation.");
    }

    /// <summary>指定したウィンドウの矩形のキャプチャを開始する。</summary>
    public void Start(IntPtr window, CaptureRect rect) => Marshal.ThrowExceptionForHR(CaptureStart(handle, window, rect));

    /// <summary>キャプチャを止める。</summary>
    public void Stop() => Marshal.ThrowExceptionForHR(CaptureStop(handle));

    /// <summary>1 秒あたりの最大フレーム数を設定する。0 で制限なし。</summary>
    public void SetFrameRate(uint framesPerSecond)
    {
        if (framesPerSecond > 240) throw new ArgumentOutOfRangeException(nameof(framesPerSecond), "FPS must be between 0 and 240.");
        Marshal.ThrowExceptionForHR(CaptureSetFrameRate(handle, framesPerSecond));
    }

    /// <summary>状態を取得する。</summary>
    public CaptureStatus GetStatus()
    {
        Marshal.ThrowExceptionForHR(CaptureGetStatus(handle, out var status));
        return status;
    }

    /// <summary>キューにあるログの件数を、取り出さずに数える。</summary>
    public uint GetPendingLogCount()
    {
        Marshal.ThrowExceptionForHR(CapturePollLogs(handle, null, 0, out uint count));
        return count;
    }

    /// <summary>キューから古い順に、<paramref name="buffer"/> に入るだけ取り出す。</summary>
    /// <returns>取り出した件数。配列の長さより少ないことは正常。</returns>
    public int PollLogs(NativeLogRecord[] buffer)
    {
        ArgumentNullException.ThrowIfNull(buffer);
        if (buffer.Length == 0) return 0;
        Marshal.ThrowExceptionForHR(CapturePollLogs(handle, buffer, (uint)buffer.Length, out uint count));
        return (int)Math.Min(count, (uint)buffer.Length);
    }

    /// <summary>キューから古い順に最大 <paramref name="capacity"/> 件取り出す。</summary>
    public NativeLogRecord[] PollLogs(int capacity)
    {
        if (capacity <= 0) return Array.Empty<NativeLogRecord>();
        var buffer = new NativeLogRecord[capacity];
        Marshal.ThrowExceptionForHR(CapturePollLogs(handle, buffer, (uint)capacity, out uint count));
        var taken = (int)Math.Min(count, (uint)capacity);
        return taken == buffer.Length ? buffer : buffer[..taken];
    }

    /// <summary>外で作ったログをキューに積む (テストやリプレイ用)。</summary>
    /// <returns>積めた件数。あふれた分は捨てられ、<see cref="CaptureStatus.LogsDropped"/> に数えられる。</returns>
    public int PushLogs(ReadOnlySpan<NativeLogRecord> records)
    {
        if (records.IsEmpty) return 0;
        var buffer = records.ToArray();
        Marshal.ThrowExceptionForHR(CapturePushLogs(handle, buffer, (uint)buffer.Length, out uint pushed));
        return (int)Math.Min(pushed, (uint)buffer.Length);
    }

    /// <summary>
    /// OCR ループを作る。<see cref="Start"/> の後に呼ぶ。
    /// </summary>
    /// <remarks>
    /// x64 の DLL でのみ動く。x86 では <see cref="NotImplementedException"/> になる。
    /// </remarks>
    public CaptureOcrSession CreateOcr(CaptureOcrConfig config)
    {
        var hr = CaptureCreateOcr(handle, in config, out var ocr);
        if (hr == unchecked((int)0x80004001)) throw new NotImplementedException("The OCR loop is only built for x64.");
        Marshal.ThrowExceptionForHR(hr);
        return new CaptureOcrSession(ocr);
    }

    /// <summary>キャプチャなしで動画フレームを処理するOCRセッションを作る。</summary>
    public CaptureOcrSession CreateReplayOcr(CaptureOcrConfig config, int width, int height)
    {
        if (width <= 0 || height <= 0)
            throw new ArgumentOutOfRangeException(nameof(width), "Replay dimensions must be positive.");
        var hr = CaptureCreateReplayOcr(handle, in config, checked((uint)width), checked((uint)height), out var ocr);
        if (hr == unchecked((int)0x80004001)) throw new NotImplementedException("The OCR loop is only built for x64.");
        Marshal.ThrowExceptionForHR(hr);
        return new CaptureOcrSession(ocr);
    }

    /// <inheritdoc />
    public void Dispose() => handle.Dispose();

    /// <summary>OCR ループのハンドル。</summary>
    public sealed class CaptureOcrSession : IDisposable
    {
        private readonly OcrHandle handle;

        internal CaptureOcrSession(OcrHandle handle) => this.handle = handle;

        /// <summary>
        /// 最新のフレームを 1 枚処理し、確定したログをキューに積む。
        /// </summary>
        /// <returns>積んだ件数。新しいフレームが無ければ 0。</returns>
        public int ProcessFrame()
        {
            var hr = CaptureProcessFrame(handle, out uint pushed);
            if (hr == 1) return 0; // S_FALSE: no new frame
            Marshal.ThrowExceptionForHR(hr);
            return (int)pushed;
        }

        /// <summary>動画フレーム1枚を処理する。</summary>
        public unsafe int ProcessRgbaFrame(ReadOnlySpan<byte> rgba, int width, int height, long timeMs)
        {
            if (timeMs < 0) throw new ArgumentOutOfRangeException(nameof(timeMs));
            var rowStride = checked(width * 4);
            if (rgba.Length != checked(rowStride * height))
                throw new ArgumentException("The RGBA buffer does not match the replay dimensions.", nameof(rgba));
            fixed (byte* pointer = rgba)
            {
                Marshal.ThrowExceptionForHR(CaptureProcessRgbaFrame(
                    handle, (IntPtr)pointer, checked((uint)width), checked((uint)height),
                    checked((uint)rowStride), checked((ulong)timeMs), out uint pushed));
                return (int)pushed;
            }
        }

        /// <summary>残っている行を確定してキューに積み、OCR セッションを継続する。</summary>
        /// <returns>積んだ件数。</returns>
        public int Flush()
        {
            Marshal.ThrowExceptionForHR(CaptureFlushOcr(handle, out uint pushed));
            return (int)pushed;
        }

        /// <summary>残っている行を <c>eof</c> として確定させ、キューに積む。</summary>
        /// <returns>積んだ件数。</returns>
        public int Finish()
        {
            Marshal.ThrowExceptionForHR(CaptureFinishOcr(handle, out uint pushed));
            return (int)pushed;
        }

        /// <inheritdoc />
        public void Dispose() => handle.Dispose();
    }
}

/// <summary><c>CaptureCreateOcr</c> が返すハンドル。</summary>
internal sealed class OcrHandle : SafeHandleZeroOrMinusOneIsInvalid
{
    public OcrHandle() : base(true) { }

    protected override bool ReleaseHandle() => CaptureClient.DestroyOcr(handle) >= 0;
}
