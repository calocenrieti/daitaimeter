using System.Runtime.InteropServices;
using System.Text;

namespace Ff14Dps.Capture;

/// <summary>
/// Windows ML の探索と、推論エンジンの事前コンパイル。
/// </summary>
/// <remarks>
/// どちらもキャプチャ セッションを必要としないので、起動直後にバックグラウンドで走らせられる。
/// x64 の DLL でのみ動く。x86 では <see cref="NotImplementedException"/> になる。
/// </remarks>
public static class OcrProbe
{
    private const string Dll = "ff14dpsdll.dll";

    private delegate int ReportCall(byte[]? buffer, uint capacity, out uint required);
    private delegate void ProgressCallback([MarshalAs(UnmanagedType.LPStr)] string provider);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureProbeOcr(byte[]? report, uint capacity, out uint required);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int CaptureWarmUpOcr(
        [MarshalAs(UnmanagedType.LPWStr)] string modelDirectory,
        uint width,
        uint height,
        ProgressCallback? progress,
        byte[]? report,
        uint capacity,
        out uint required);

    /// <summary>
    /// アダプタ、Windows ML のカタログ、ONNX Runtime のプロバイダー、そして実際に試す順番を返す。
    /// </summary>
    public static string Describe() => Read(CaptureProbeOcr);

    /// <summary>
    /// 指定したフレーム サイズでパイプラインを 1 度組み立てて捨てる。
    /// </summary>
    /// <remarks>
    /// プロバイダーがエンジンをコンパイルするのはこの瞬間なので、最初の計測で待たされなくなる。
    /// エンジンは 1 つの形に対して作られるため、<paramref name="width"/> と
    /// <paramref name="height"/> はキャプチャ範囲のサイズでなければならない。
    /// </remarks>
    /// <returns>選ばれたプロバイダーと所要時間のレポート。</returns>
    public static string WarmUp(
        string modelDirectory,
        int width,
        int height,
        Action<string>? downloadStarted = null)
    {
        ArgumentException.ThrowIfNullOrEmpty(modelDirectory);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(width);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(height);
        ProgressCallback? callback = downloadStarted is null ? null : provider => downloadStarted(provider);
        return Read((byte[]? buffer, uint capacity, out uint required) =>
            CaptureWarmUpOcr(
                modelDirectory,
                (uint)width,
                (uint)height,
                callback,
                buffer,
                capacity,
                out required));
    }

    private static string Read(ReportCall call)
    {
        var hr = call(null, 0, out uint required);
        if (hr == unchecked((int)0x80004001)) throw new NotImplementedException("Windows ML discovery is only built for x64.");
        Marshal.ThrowExceptionForHR(hr);
        if (required == 0) return string.Empty;

        var buffer = new byte[required];
        Marshal.ThrowExceptionForHR(call(buffer, required, out uint written));
        var length = (int)Math.Min(written, required);
        while (length > 0 && buffer[length - 1] == 0) length--;
        return Encoding.UTF8.GetString(buffer, 0, length);
    }
}
