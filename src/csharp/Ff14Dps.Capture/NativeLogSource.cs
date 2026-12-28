using Ff14Dps.LogProcessing;

namespace Ff14Dps.Capture;

/// <summary>
/// DLL のログ キューから <see cref="LogRecord"/> を取り出す。
/// </summary>
/// <remarks>
/// <para>
/// <c>CapturePollLogs</c> は JSON を経由せず <c>CaptureLogRecord</c> をそのまま返すので、
/// JSONL を読み直すより速く、文字列の往復もない。中身は
/// <see cref="LogRecordReader.ReadFile"/> で読んだものと同じ <see cref="LogRecord"/> になる。
/// </para>
/// <para>
/// 取り出したログはキューから消える。取りこぼしたくない場合は
/// <see cref="Poll"/> を毎フレーム呼ぶか、<see cref="PendingCount"/> を見てから呼ぶ。
/// </para>
/// </remarks>
public sealed class NativeLogSource : IDisposable
{
    private readonly CaptureClient client;
    private readonly bool ownsClient;
    private readonly NativeLogRecord[] buffer;

    /// <summary>既存のセッションに相乗りする。</summary>
    /// <param name="client">ログを読むセッション。</param>
    /// <param name="batchSize">1 回の <see cref="Poll"/> で取り出す最大件数。</param>
    public NativeLogSource(CaptureClient client, int batchSize = 64)
    {
        ArgumentNullException.ThrowIfNull(client);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(batchSize);

        this.client = client;
        ownsClient = false;
        buffer = new NativeLogRecord[batchSize];
    }

    private NativeLogSource(CaptureClient client, bool ownsClient, int batchSize)
        : this(client, batchSize) => this.ownsClient = ownsClient;

    /// <summary>専用のセッションを作る。キャプチャを始めるには <see cref="Client"/> を使う。</summary>
    public static NativeLogSource Create(int batchSize = 64) => new(new CaptureClient(), true, batchSize);

    /// <summary>このソースが使っているセッション。</summary>
    public CaptureClient Client => client;

    /// <summary>キューにあるログの件数。取り出さない。</summary>
    public int PendingCount => (int)client.GetPendingLogCount();

    /// <summary>キューがあふれて捨てた件数。0 以外なら合計は不完全。</summary>
    public ulong DroppedCount => client.GetStatus().LogsDropped;

    /// <summary>キューから古い順に最大 <c>batchSize</c> 件取り出す。</summary>
    /// <returns>取り出したログ。空のこともある。</returns>
    public IReadOnlyList<LogRecord> Poll()
    {
        var taken = client.PollLogs(buffer);
        if (taken == 0)
        {
            return Array.Empty<LogRecord>();
        }

        var result = new LogRecord[taken];
        for (var i = 0; i < taken; i++)
        {
            result[i] = LogRecordReader.FromNative(buffer[i]);
        }

        return result;
    }

    /// <summary>キューが空になるまで <see cref="Poll"/> を繰り返す。</summary>
    public IReadOnlyList<LogRecord> PollAll()
    {
        var result = new List<LogRecord>();
        while (true)
        {
            var batch = Poll();
            if (batch.Count == 0)
            {
                return result;
            }

            result.AddRange(batch);
        }
    }

    /// <summary>外で作ったログをキューに積む (テストやリプレイ用)。</summary>
    /// <returns>積めた件数。あふれた分は捨てられ、<see cref="DroppedCount"/> に数えられる。</returns>
    public int Push(IEnumerable<LogRecord> records)
    {
        ArgumentNullException.ThrowIfNull(records);

        var natives = records.Select(LogRecordReader.ToNative).ToArray();
        return natives.Length == 0 ? 0 : client.PushLogs(natives);
    }

    /// <inheritdoc />
    public void Dispose()
    {
        if (ownsClient)
        {
            client.Dispose();
        }
    }
}
