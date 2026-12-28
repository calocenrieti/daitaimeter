using System.Runtime.InteropServices;
using System.Text;

namespace Ff14Dps.LogProcessing;

/// <summary>
/// <c>src/capture/capture_api.h</c> の <c>CaptureLogRecord</c> と同じメモリ配置を持つ構造体。
/// </summary>
/// <remarks>
/// <para>
/// <c>CapturePollLogs</c> / <c>CapturePushLogs</c> は JSON を経由せず、この構造体を
/// そのままコピーする。したがって <c>capture_api.h</c> の
/// <c>CAPTURE_LOG_*</c> 定数とフィールド順を変えたときは、ここも必ず合わせる。
/// </para>
/// <para>
/// 文字列は UTF-8 の NUL 終端。長さが足りない場合は DLL 側で切り詰められ、
/// 元のバイト長が <see cref="TextLength"/> などに入る。
/// </para>
/// </remarks>
[StructLayout(LayoutKind.Sequential)]
public unsafe struct NativeLogRecord
{
    /// <summary><c>CAPTURE_LOG_TEXT_CAPACITY</c>。</summary>
    public const int TextCapacity = 1024;

    /// <summary><c>CAPTURE_LOG_SESSION_CAPACITY</c>。</summary>
    public const int SessionCapacity = 64;

    /// <summary><c>CAPTURE_LOG_NOTE_CAPACITY</c>。</summary>
    public const int NoteCapacity = 64;

    /// <summary><c>CAPTURE_LOG_NOTE_COUNT</c>。</summary>
    public const int NoteCount = 4;

    /// <summary><c>CAPTURE_LOG_ROW_ID_COUNT</c>。</summary>
    public const int RowIdCapacity = 8;

    /// <summary><c>CAPTURE_LOG_DIAGNOSTIC_CAPACITY</c>。</summary>
    public const int DiagnosticCapacity = 8192;

    /// <summary>確定した順に振られる通し番号。</summary>
    public ulong SendId;

    /// <summary>確定を検出したフレーム番号。</summary>
    public ulong FrameId;

    /// <summary>確定を検出した時刻 (ミリ秒)。</summary>
    public ulong CaptureTimeMs;

    /// <summary>この行を最初に画面で見つけた時刻 (ミリ秒)。</summary>
    public ulong FirstSeenMs;

    /// <summary>OCR 結果のテキスト (UTF-8、NUL 終端)。</summary>
    public fixed byte Text[TextCapacity];

    /// <summary>切り詰める前の UTF-8 バイト長。</summary>
    public uint TextLength;

    /// <summary>行頭にタイムスタンプが写っていたら非 0。</summary>
    public uint HasTimestamp;

    /// <summary>-1 不明 / 0 アイコン無し / 1 PHYS / 2 MAG / 3 SPEC。</summary>
    public int DamageType;

    /// <summary>0 <c>scrolled_off</c> / 1 <c>idle</c> / 2 <c>eof</c>。</summary>
    public int Reason;

    /// <summary>OCR 結果が不確かなら非 0。</summary>
    public uint Uncertain;

    /// <summary><see cref="Notes"/> の有効な要素数。</summary>
    public uint NoteCountValue;

    /// <summary>不確かと判定された理由。<c>[NoteCount][NoteCapacity]</c> の 2 次元配列。</summary>
    public fixed byte Notes[NoteCount * NoteCapacity];

    /// <summary><see cref="RowIds"/> の有効な要素数。</summary>
    public uint RowIdCount;

    /// <summary>この行を構成する検出の ID。</summary>
    public fixed ulong RowIds[RowIdCapacity];

    /// <summary>折り返しを結合した場合の親行の ID。</summary>
    public ulong ParentRowId;

    /// <summary>OCR の信頼度。</summary>
    public float Confidence;

    /// <summary>0 <c>provisional</c> / 1 <c>committed</c> / 2 <c>sent</c>。</summary>
    public int Status;

    /// <summary>キャプチャ セッションの ID (UTF-8、NUL 終端)。</summary>
    public fixed byte SessionId[SessionCapacity];

    /// <summary>切り詰める前の診断 JSON の UTF-8 バイト長。</summary>
    public uint DiagnosticLength;

    /// <summary>YOLO・OCR 診断 JSON (UTF-8、NUL 終端)。</summary>
    public fixed byte Diagnostics[DiagnosticCapacity];

    /// <summary>ネイティブの構造体を <see cref="LogRecord"/> に変換する。</summary>
    public static LogRecord ToLogRecord(in NativeLogRecord native)
    {
        fixed (NativeLogRecord* self = &native)
        {
            var notes = new string[Math.Min(native.NoteCountValue, NoteCount)];
            for (var i = 0; i < notes.Length; i++)
            {
                notes[i] = ReadString(self->Notes + (i * NoteCapacity), NoteCapacity);
            }

            var rowIds = new ulong[Math.Min(native.RowIdCount, RowIdCapacity)];
            for (var i = 0; i < rowIds.Length; i++)
            {
                rowIds[i] = self->RowIds[i];
            }

            return new LogRecord
            {
                SendId = native.SendId,
                FrameId = native.FrameId,
                CaptureTimeMs = unchecked((long)native.CaptureTimeMs),
                FirstSeenMs = unchecked((long)native.FirstSeenMs),
                Text = ReadString(self->Text, TextCapacity),
                HasTimestamp = native.HasTimestamp != 0,
                DamageType = native.DamageType,
                Reason = ReasonFromNative(native.Reason),
                Uncertain = native.Uncertain != 0,
                Notes = notes,
                RowIds = rowIds,
                ParentRowId = native.ParentRowId,
                Confidence = native.Confidence,
                Status = StatusFromNative(native.Status),
                SessionId = ReadString(self->SessionId, SessionCapacity),
                DiagnosticJson = ReadString(self->Diagnostics, DiagnosticCapacity),
            };
        }
    }

    /// <summary><see cref="LogRecord"/> をネイティブの構造体に変換する。</summary>
    public static void FromLogRecord(LogRecord record, out NativeLogRecord native)
    {
        ArgumentNullException.ThrowIfNull(record);

        native = default;
        native.SendId = record.SendId;
        native.FrameId = record.FrameId;
        native.CaptureTimeMs = unchecked((ulong)record.CaptureTimeMs);
        native.FirstSeenMs = unchecked((ulong)record.FirstSeenMs);
        native.HasTimestamp = record.HasTimestamp ? 1u : 0u;
        native.DamageType = record.DamageType;
        native.Reason = ReasonToNative(record.Reason);
        native.Uncertain = record.Uncertain ? 1u : 0u;
        native.ParentRowId = record.ParentRowId;
        native.Confidence = record.Confidence;
        native.Status = StatusToNative(record.Status);

        fixed (NativeLogRecord* self = &native)
        {
            native.TextLength = WriteString(record.Text, self->Text, TextCapacity);

            var notes = record.Notes ?? Array.Empty<string>();
            var noteCount = Math.Min(notes.Count, NoteCount);
            for (var i = 0; i < noteCount; i++)
            {
                WriteString(notes[i], self->Notes + (i * NoteCapacity), NoteCapacity);
            }

            native.NoteCountValue = (uint)noteCount;

            var rowIds = record.RowIds ?? Array.Empty<ulong>();
            var rowIdCount = Math.Min(rowIds.Count, RowIdCapacity);
            for (var i = 0; i < rowIdCount; i++)
            {
                self->RowIds[i] = rowIds[i];
            }

            native.RowIdCount = (uint)rowIdCount;

            WriteString(record.SessionId, self->SessionId, SessionCapacity);
            native.DiagnosticLength = WriteString(record.DiagnosticJson, self->Diagnostics, DiagnosticCapacity);
        }
    }

    /// <summary>確定理由の文字列を <c>CaptureLogRecord::reason</c> の値に変換する。</summary>
    public static int ReasonToNative(string? reason) => reason switch
    {
        "idle" => 1,
        "eof" => 2,
        _ => 0,
    };

    /// <summary><c>CaptureLogRecord::reason</c> の値を確定理由の文字列に変換する。</summary>
    public static string ReasonFromNative(int reason) => reason switch
    {
        1 => "idle",
        2 => "eof",
        _ => "scrolled_off",
    };

    /// <summary>状態の文字列を <c>CaptureLogRecord::status</c> の値に変換する。</summary>
    public static int StatusToNative(string? status) => status switch
    {
        "committed" => 1,
        "sent" => 2,
        _ => 0,
    };

    /// <summary><c>CaptureLogRecord::status</c> の値を状態の文字列に変換する。</summary>
    public static string StatusFromNative(int status) => status switch
    {
        1 => "committed",
        2 => "sent",
        _ => "provisional",
    };

    private static string ReadString(byte* buffer, int capacity)
    {
        var length = 0;
        while (length < capacity && buffer[length] != 0)
        {
            length++;
        }

        return length == 0 ? string.Empty : Encoding.UTF8.GetString(buffer, length);
    }

    private static uint WriteString(string? value, byte* buffer, int capacity)
    {
        var bytes = Encoding.UTF8.GetBytes(value ?? string.Empty);
        var copied = Math.Min(bytes.Length, capacity - 1);
        if (copied > 0)
        {
            bytes.AsSpan(0, copied).CopyTo(new Span<byte>(buffer, copied));
        }

        buffer[copied] = 0;
        return (uint)bytes.Length;
    }
}
