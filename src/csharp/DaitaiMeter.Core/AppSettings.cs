namespace DaitaiMeter.Core;

/// <summary>キャプチャする矩形。ウィンドウ座標で持つ。</summary>
public sealed class CaptureRegionSettings
{
    /// <summary>左端。</summary>
    public int X { get; set; }

    /// <summary>上端。</summary>
    public int Y { get; set; }

    /// <summary>幅。</summary>
    public int Width { get; set; }

    /// <summary>高さ。</summary>
    public int Height { get; set; }

    /// <summary>まだ設定されていないか。</summary>
    public bool IsConfigured => Width > 0 && Height > 0;

    /// <summary>複製する。</summary>
    public CaptureRegionSettings Clone() => new() { X = X, Y = Y, Width = Width, Height = Height };

    /// <summary>同じ内容か。</summary>
    public bool SameAs(CaptureRegionSettings? other) =>
        other is not null && X == other.X && Y == other.Y && Width == other.Width && Height == other.Height;

    /// <inheritdoc />
    public override string ToString() => $"{X},{Y} {Width}x{Height}";
}

/// <summary>アプリの設定。次回起動時に読み直す。</summary>
public sealed class AppSettings
{
    /// <summary>設定ファイルの書式。</summary>
    public const int CurrentVersion = 3;

    /// <summary>キャプチャの既定 FPS。</summary>
    public const int DefaultCaptureFps = 30;

    /// <summary>既定のパーティ人数。</summary>
    public const int DefaultPartySize = 8;

    /// <summary>設定できるパーティ人数の下限。</summary>
    public const int MinPartySize = 1;

    /// <summary>設定できるパーティ人数の上限。</summary>
    public const int MaxPartySize = 64;

    /// <summary>版 1 の既定 FPS。読み込み時に新しい既定へ移すために覚えておく。</summary>
    private const int LegacyDefaultCaptureFps = 10;

    /// <summary>版 2 の戦闘終了タイムアウト。新しい既定へ移すために覚えておく。</summary>
    private const int LegacyDefaultEncounterIdleTimeoutSeconds = 180;

    /// <summary>設定できる FPS の下限。</summary>
    public const int MinCaptureFps = 1;

    /// <summary>設定できる FPS の上限 (<c>CaptureSetFrameRate</c> に合わせる)。</summary>
    public const int MaxCaptureFps = 240;

    /// <summary>戦闘終了とみなす無通信時間の既定値 (秒)。</summary>
    public const int DefaultEncounterIdleTimeoutSeconds = 90;

    /// <summary>設定できる戦闘終了タイムアウトの下限 (秒)。</summary>
    public const int MinEncounterIdleTimeoutSeconds = 1;

    /// <summary>設定できる戦闘終了タイムアウトの上限 (秒)。</summary>
    public const int MaxEncounterIdleTimeoutSeconds = 3600;

    /// <summary>タイムライン用テンポラリーセッションの既定保持件数。</summary>
    public const int DefaultTimelineTemporarySessionCount = 5;

    /// <summary>タイムライン用テンポラリーセッションの最小保持件数。</summary>
    public const int MinTimelineTemporarySessionCount = 1;

    /// <summary>タイムライン用テンポラリーセッションの最大保持件数。</summary>
    public const int MaxTimelineTemporarySessionCount = 100;

    /// <summary>背景の既定透過度 (%)。</summary>
    public const int DefaultBackgroundTransparencyPercent = 0;

    /// <summary>設定できる背景透過度の上限 (%)。</summary>
    public const int MaxBackgroundTransparencyPercent = 100;

    /// <summary>書式の版。</summary>
    public int Version { get; set; } = CurrentVersion;

    /// <summary>キャプチャ範囲。</summary>
    public CaptureRegionSettings CaptureRegion { get; set; } = new();

    /// <summary>OCR crop の既定余白 (px)。</summary>
    public const int DefaultOcrCropMargin = 3;

    /// <summary>OCR crop 余白の下限。</summary>
    public const int MinOcrCropMargin = 0;

    /// <summary>OCR crop 余白の上限。</summary>
    public const int MaxOcrCropMargin = 16;

    /// <summary>キャプチャの FPS。</summary>
    public int CaptureFps { get; set; } = DefaultCaptureFps;

    /// <summary>戦闘終了とみなす無通信時間 (秒)。</summary>
    public int EncounterIdleTimeoutSeconds { get; set; } = DefaultEncounterIdleTimeoutSeconds;

    /// <summary>YOLO bbox の外側をOCRへ渡すときに広げる余白 (px)。</summary>
    public int OcrCropMargin { get; set; } = DefaultOcrCropMargin;

    /// <summary>名前で表示する登録者。未登録なら <see langword="null"/>。</summary>
    public string? DisplayName { get; set; }

    /// <summary>登録者名を最後に変えた時刻 (UTC)。未変更なら <see langword="null"/>。</summary>
    public DateTimeOffset? DisplayNameChangedAtUtc { get; set; }

    /// <summary>パーティ平均の計算に使う人数。</summary>
    public int PartySize { get; set; } = DefaultPartySize;

    /// <summary>詳細 (登録者以外のメンバー) を開いたままにするか。</summary>
    public bool ShowDetails { get; set; }

    /// <summary>常に手前に表示するか。</summary>
    public bool AlwaysOnTop { get; set; }

    /// <summary>テーマ設定。<c>system</c>、<c>light</c>、<c>dark</c> のいずれか。</summary>
    public string ThemeMode { get; set; } = "system";

    /// <summary>ウィンドウ背景の透過度 (%)。</summary>
    public int BackgroundTransparencyPercent { get; set; } = DefaultBackgroundTransparencyPercent;

    /// <summary>OCR 後の確定ログをデバッグ用に保存するか。</summary>
    public bool SaveRawLogs { get; set; }

    /// <summary>DPS 計算に渡したダメージイベントをデバッグ用に保存するか。</summary>
    public bool SaveDpsCalculationText { get; set; }

    /// <summary>タイムライン生成用の匿名化済みバトルログを一時保存するか。</summary>
    public bool SaveTimelineLogs { get; set; } = true;

    /// <summary>一時保存するタイムラインセッションの最大件数。</summary>
    public int TimelineTemporarySessionCount { get; set; } = DefaultTimelineTemporarySessionCount;

    /// <summary>FFmpeg でキャプチャ動画を保存するか。</summary>
    public bool SaveDebugVideo { get; set; }

    /// <summary>プレイヤー名を匿名ラベルに変換しないか。</summary>
    public bool DisablePlayerAnonymization { get; set; }

    /// <summary>ウィンドウの幅。未設定なら既定サイズ。</summary>
    public double? WindowWidth { get; set; }

    /// <summary>ウィンドウの高さ。未設定なら既定サイズ。</summary>
    public double? WindowHeight { get; set; }

    /// <summary>読み込んだ値を実行できる範囲に収める。</summary>
    public void Normalize()
    {
        // 版 1 の既定は 10 FPS だった。既定のままの設定だけ新しい既定に合わせる。
        if (Version < 2 && CaptureFps == LegacyDefaultCaptureFps)
        {
            CaptureFps = DefaultCaptureFps;
        }
        if (Version < 3 && EncounterIdleTimeoutSeconds == LegacyDefaultEncounterIdleTimeoutSeconds)
        {
            EncounterIdleTimeoutSeconds = DefaultEncounterIdleTimeoutSeconds;
        }

        Version = CurrentVersion;
        CaptureFps = Math.Clamp(CaptureFps, MinCaptureFps, MaxCaptureFps);
        EncounterIdleTimeoutSeconds = Math.Clamp(
            EncounterIdleTimeoutSeconds,
            MinEncounterIdleTimeoutSeconds,
            MaxEncounterIdleTimeoutSeconds);
        OcrCropMargin = Math.Clamp(OcrCropMargin, MinOcrCropMargin, MaxOcrCropMargin);
        PartySize = Math.Clamp(PartySize, MinPartySize, MaxPartySize);
        TimelineTemporarySessionCount = Math.Clamp(
            TimelineTemporarySessionCount,
            MinTimelineTemporarySessionCount,
            MaxTimelineTemporarySessionCount);
        ThemeMode = ThemeMode is "light" or "dark" ? ThemeMode : "system";
        BackgroundTransparencyPercent = Math.Clamp(
            BackgroundTransparencyPercent,
            0,
            MaxBackgroundTransparencyPercent);
        CaptureRegion ??= new CaptureRegionSettings();
        CaptureRegion.Width = Math.Max(0, CaptureRegion.Width);
        CaptureRegion.Height = Math.Max(0, CaptureRegion.Height);
        DisplayName = NameNormalizer.Normalize(DisplayName) is { Length: > 0 } name ? name : null;
        if (WindowWidth is { } width && (double.IsNaN(width) || width < 200))
        {
            WindowWidth = null;
        }

        if (WindowHeight is { } height && (double.IsNaN(height) || height < 200))
        {
            WindowHeight = null;
        }
    }
}
