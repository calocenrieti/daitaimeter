namespace Ff14Dps.LogProcessing;

/// <summary>
/// DLL が確定させたログ 1 行。
/// <c>src/ocr/offline_rows.h</c> の <c>RawLogRecord</c> と
/// <c>src/ocr/log_worker.cpp</c> の <c>RecordJson</c> が出力する JSON に対応する。
/// </summary>
/// <remarks>
/// 折り返しの結合・アイコン種別の判定・タイムスタンプの有無は DLL 側で済んでいる。
/// ここには「どの行が、いつ確定したか」だけが入り、文字列の解釈は
/// <see cref="BattleLogParser"/> が行う。
/// </remarks>
public sealed class LogRecord
{
    /// <summary>確定した順に振られる通し番号。</summary>
    public ulong SendId { get; init; }

    /// <summary>確定を検出したフレーム番号。</summary>
    public ulong FrameId { get; init; }

    /// <summary>確定を検出した時刻 (ミリ秒)。</summary>
    public long CaptureTimeMs { get; init; }

    /// <summary>この行を最初に画面で見つけた時刻 (ミリ秒)。</summary>
    public long FirstSeenMs { get; init; }

    /// <summary>OCR 結果のテキスト。アイコンは <c>[PHYS]</c> などのトークンで埋め込まれている。</summary>
    public string Text { get; init; } = string.Empty;

    /// <summary>行頭にタイムスタンプが写っていたか。</summary>
    public bool HasTimestamp { get; init; }

    /// <summary>DLL が判定したダメージ種別。<see cref="DamageType"/> と同じ値を使う。</summary>
    public int DamageType { get; init; } = -1;

    /// <summary>確定の理由 (<c>scrolled_off</c> / <c>idle</c> / <c>eof</c>)。</summary>
    public string Reason { get; init; } = string.Empty;

    /// <summary>OCR 結果が不確かだったか。</summary>
    public bool Uncertain { get; init; }

    /// <summary>不確かと判定された理由。</summary>
    public IReadOnlyList<string> Notes { get; init; } = Array.Empty<string>();

    /// <summary>この行を構成する検出の ID。</summary>
    public IReadOnlyList<ulong> RowIds { get; init; } = Array.Empty<ulong>();

    /// <summary>折り返しを結合した場合の親行の ID。</summary>
    public ulong ParentRowId { get; init; }

    /// <summary>OCR の信頼度。</summary>
    public float Confidence { get; init; }

    /// <summary>DLL 側の状態 (<c>provisional</c> / <c>committed</c> / <c>sent</c>)。</summary>
    public string Status { get; init; } = string.Empty;

    /// <summary>キャプチャ セッションの ID。</summary>
    public string SessionId { get; init; } = string.Empty;

    /// <summary>YOLO・OCR・行追跡の診断情報。JSON 配列。</summary>
    public string DiagnosticJson { get; init; } = string.Empty;

    /// <inheritdoc />
    public override string ToString() => Text;
}