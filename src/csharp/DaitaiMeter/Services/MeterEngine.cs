using System.ComponentModel;
using System.Diagnostics;
using DaitaiMeter.Core;
using Ff14Dps.Capture;
using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Services;

/// <summary>集計スレッドから UI に渡す 1 回分の更新。</summary>
/// <param name="Snapshot">集計結果。まだ何も無ければ <see langword="null"/>。</param>
/// <param name="InCombat">戦闘中か。</param>
/// <param name="IsRunning">計測を続けるか。<see langword="false"/> なら終了している。</param>
/// <param name="Status">画面に出す状態の説明。</param>
/// <param name="DroppedLogs">あふれて捨てたログの件数。</param>
internal sealed record MeterUpdate(
    DpsSnapshot? Snapshot,
    bool InCombat,
    bool IsRunning,
    string Status,
    ulong DroppedLogs,
    string? ReplayPath = null,
    long? ReplayPositionMs = null,
    double? ReplayDurationSeconds = null);

/// <summary>
/// キャプチャと OCR と集計を 1 本のスレッドで回す。
/// </summary>
/// <remarks>
/// <para>
/// ネイティブのキャプチャと OCR は同じスレッドから呼び続ける必要があるため、
/// 専用スレッドを立てて <c>ProcessFrame</c> → ログ取り出し → 解析 → 集計 を繰り返す。
/// </para>
/// <para>
/// 時刻はネイティブ側と同じ <see cref="Stopwatch"/> 由来のミリ秒を使う。
/// <c>DateTimeOffset</c> を使うと集計の経過時間が合わない。
/// </para>
/// </remarks>
internal sealed class MeterEngine : IDisposable
{
    private const int PublishIntervalMs = 200;

    private readonly object _gate = new();
    private Thread? _thread;
    private CancellationTokenSource? _cancellation;
    private int _resetRequested;

    /// <summary>集計スレッドからの更新。別スレッドから上がるので UI 側で待ち合わせる。</summary>
    public event EventHandler<MeterUpdate>? Updated;

    /// <summary>計測中か。</summary>
    public bool IsRunning
    {
        get
        {
            lock (_gate)
            {
                return _thread is not null;
            }
        }
    }

    /// <summary>ネイティブ側と同じ時計の現在時刻 (ミリ秒)。</summary>
    public static long NowMs() => (long)(Stopwatch.GetTimestamp() * 1000.0 / Stopwatch.Frequency);

    /// <summary>計測を始める。既に動いていれば止めてから始める。</summary>
    /// <param name="settings">使う設定。</param>
    public void Start(AppSettings settings) => StartCore(settings, null);

    /// <summary>録画済み動画をYOLO/OCRし、同じDPSパスへ流す。</summary>
    public void StartReplay(AppSettings settings, string videoPath) => StartCore(settings, videoPath);

    private void StartCore(AppSettings settings, string? replayPath)
    {
        Stop();

        var cancellation = new CancellationTokenSource();
        var thread = new Thread(() => Run(settings, replayPath, cancellation.Token))
        {
            IsBackground = true,
            Name = replayPath is null ? "DaitaiMeter.Meter" : "DaitaiMeter.Replay",
        };

        lock (_gate)
        {
            Interlocked.Exchange(ref _resetRequested, 0);
            _cancellation = cancellation;
            _thread = thread;
        }

        thread.Start();
    }

    /// <summary>実行中のダメージ集計だけを初期化する。</summary>
    public void Reset() => Interlocked.Exchange(ref _resetRequested, 1);

    /// <summary>計測を止める。</summary>
    public void Stop()
    {
        Thread? thread;
        CancellationTokenSource? cancellation;
        lock (_gate)
        {
            thread = _thread;
            cancellation = _cancellation;
            _thread = null;
            _cancellation = null;
        }

        if (thread is null)
        {
            return;
        }

        cancellation?.Cancel();
        thread.Join(TimeSpan.FromSeconds(5));
    }

    /// <inheritdoc />
    public void Dispose() => Stop();

    private void Run(AppSettings settings, string? replayPath, CancellationToken token)
    {
        var parser = new BattleLogParser { DummySourceFallback = settings.DisplayName };
        var tracker = new EncounterTracker(settings.EncounterIdleTimeoutSeconds * 1000L);
        var actorNames = new NameAnonymizer { RegisteredName = settings.DisplayName };
        actorNames.Canonicalize(settings.DisplayName);
        foreach (var petName in PetRegistry.CreateWithDefaultPets().PetNames)
        {
            tracker.Pets.RegisterUnknown(petName);
        }
        CaptureClient? client = null;
        NativeLogSource? source = null;
        CaptureClient.CaptureOcrSession? ocr = null;
        VideoReplayDecoder? replay = null;
        DebugLogWriter? debugLogs = null;
        DebugVideoRecorder? video = null;
        TimelineSessionRecorder? timeline = null;
        IntPtr targetWindow = IntPtr.Zero;
        var status = "準備中";
        var dropped = 0UL;
        var ocrFinished = false;
        var replayCompleted = false;

        try
        {
            if (AppState.DebugFeaturesEnabled)
            {
                debugLogs = DebugLogWriter.Create(settings, false, replayPath is not null);
            }

            var modelDirectory = ModelLocator.Resolve();
            if (modelDirectory is null)
            {
                Publish(null, false, false, "モデルが見つかりません。実行ファイルと同じ場所の model フォルダーを確認してください。", 0);
                return;
            }

            client = new CaptureClient();
            source = new NativeLogSource(client);
            var ocrConfig = new CaptureOcrConfig
            {
                ModelDirectory = modelDirectory,
                Gpu = 1,
                GpuOcr = 1,
                OcrBatch = 0,
                OcrCropMargin = (uint)(AppState.DebugFeaturesEnabled
                    ? settings.OcrCropMargin
                    : AppSettings.DefaultOcrCropMargin),
                EpPolicy = null,
                DebugFrameLogPath = settings.SaveDebugVideo ? debugLogs?.FrameLogPath : null,
            };

            if (replayPath is not null)
            {
                replay = VideoReplayDecoder.Start(replayPath);
                ocr = client.CreateReplayOcr(ocrConfig, replay.Info.Width, replay.Info.Height);
                status = $"動画リプレイ中 ({VideoReplayDecoder.Fps} fps)";
                Publish(null, false, true, status, 0, replayPath, 0, replay.Info.DurationSeconds);
            }
            else
            {
                CaptureWindow? target = null;
                while (!token.IsCancellationRequested)
                {
                    var windows = CaptureClient.GetWindows();
                    if (windows.Length > 0)
                    {
                        target = windows[0];
                        break;
                    }

                    Publish(null, false, true,
                        "FF14 のウィンドウを待機中です。ゲームを起動すると自動で計測を開始します。", 0);
                    token.WaitHandle.WaitOne(TimeSpan.FromSeconds(1));
                }

                if (target is not { } window || token.IsCancellationRequested)
                {
                    return;
                }

                targetWindow = window.Hwnd;
                Publish(null, false, true, "FF14 のウィンドウを検出しました。キャプチャを開始します。", 0);
                var region = settings.CaptureRegion;
                var rect = region.IsConfigured
                    ? new CaptureRect { X = region.X, Y = region.Y, Width = region.Width, Height = region.Height }
                    : new CaptureRect();
                client.Start(window.Hwnd, rect);
                client.SetFrameRate((uint)Math.Clamp(settings.CaptureFps, AppSettings.MinCaptureFps, AppSettings.MaxCaptureFps));
                ocr = client.CreateOcr(ocrConfig);
                status = "計測中";
            }

            if (AppState.DebugFeaturesEnabled && replayPath is null && settings.SaveDebugVideo && debugLogs is not null)
            {
                video = DebugVideoRecorder.Start(
                    targetWindow,
                    settings,
                    debugLogs.SessionDirectory,
                    debugLogs.FrameLogPath,
                    NowMs());
                status += " ／ デバッグ動画を録画中";
            }

            var lastPublish = 0L;
            var runStartedAt = NowMs();
            var timelineOriginMs = replay is null ? runStartedAt : 0L;
            timeline = TimelineSessionRecorder.CreateAsync(
                settings,
                timelineOriginMs,
                token).GetAwaiter().GetResult();
            var replayStartedAt = runStartedAt;
            var replayTimelinePositionMs = 0L;
            var recordsSeen = 0;
            var damageEventsSeen = 0;
            while (!token.IsCancellationRequested)
            {
                if (Interlocked.Exchange(ref _resetRequested, 0) != 0)
                {
                    ocr?.Flush();
                    if (source is not null)
                    {
                        foreach (var record in source.PollAll())
                        {
                            debugLogs?.WriteRaw(record);
                            Feed(parser, tracker, record, settings.DisplayName, actorNames, debugLogs,
                                timeline);
                        }
                    }

                    var timelineError = CompleteTimelineSession(timeline);
                    timeline = null;
                    parser.Reset();
                    tracker.Reset();
                    actorNames.Reset();
                    recordsSeen = 0;
                    damageEventsSeen = 0;
                    runStartedAt = NowMs();
                    timelineOriginMs = replay is null ? runStartedAt : replayTimelinePositionMs;
                    try
                    {
                        timeline = TimelineSessionRecorder.CreateAsync(
                            settings,
                            timelineOriginMs,
                            token).GetAwaiter().GetResult();
                    }
                    catch (Exception exception) when (
                        exception is IOException or UnauthorizedAccessException or InvalidOperationException)
                    {
                        timelineError ??= exception.Message;
                    }

                    var resetStatus = "ダメージをリセットしました";
                    if (!string.IsNullOrEmpty(timelineError))
                    {
                        resetStatus += " ／ タイムラインログの保存に失敗しました: " + timelineError;
                    }
                    Publish(null, false, true, resetStatus, dropped,
                        replayPath, replay is not null ? replayTimelinePositionMs : null,
                        replay?.Info.DurationSeconds);
                }

                var now = replay is null ? NowMs() : 0L;

                if (replay is not null)
                {
                    var frame = replay.ReadFrameAsync(token).GetAwaiter().GetResult();
                    if (frame is null)
                    {
                        ocr!.Finish();
                        ocrFinished = true;
                        replayCompleted = true;
                        foreach (var record in source!.PollAll())
                        {
                            recordsSeen++;
                            debugLogs?.WriteRaw(record);
                            damageEventsSeen += Feed(
                                parser, tracker, record, settings.DisplayName, actorNames, debugLogs,
                                timeline);
                        }
                        now = checked((long)(replay.Info.DurationSeconds * 1000));
                        tracker.Update(now);
                        Publish(tracker.Aggregator.Snapshot(now), tracker.InCombat, false,
                            "動画リプレイ完了", dropped, replayPath, now, replay.Info.DurationSeconds);
                        break;
                    }

                    now = frame.PositionMs;
                    replayTimelinePositionMs = now;
                    ocr!.ProcessRgbaFrame(frame.Rgba, replay.Info.Width, replay.Info.Height, now);
                    foreach (var record in source!.PollAll())
                    {
                        recordsSeen++;
                        debugLogs?.WriteRaw(record);
                        damageEventsSeen += Feed(
                            parser, tracker, record, settings.DisplayName, actorNames, debugLogs,
                            timeline);
                    }
                    dropped = source.DroppedCount;

                    var targetWallMs = replayStartedAt + now;
                    var sleepMs = targetWallMs - NowMs();
                    if (sleepMs > 0) Thread.Sleep((int)Math.Min(sleepMs, 1_000));
                }
                else
                {
                    ocr!.ProcessFrame();
                    foreach (var record in source!.PollAll())
                    {
                        recordsSeen++;
                        debugLogs?.WriteRaw(record);
                        damageEventsSeen += Feed(
                            parser, tracker, record, settings.DisplayName, actorNames, debugLogs,
                            timeline);
                    }

                    dropped = source.DroppedCount;
                }

                tracker.Update(now);

                if (now - lastPublish >= PublishIntervalMs)
                {
                    lastPublish = now;
                    var snapshot = tracker.InCombat
                        ? tracker.Aggregator.Snapshot(now)
                        : tracker.Aggregator.Snapshot();
                    var visibleStatus = recordsSeen >= 5 && damageEventsSeen == 0 && now - runStartedAt >= 10_000
                        ? "計測範囲からDPSログを検出できません。バトルログの表示タブとキャプチャ範囲を確認してください"
                        : status;
                    visibleStatus = WithTimelineStatus(visibleStatus, timeline);
                    Publish(snapshot, tracker.InCombat, true, visibleStatus, dropped,
                        replayPath, replay is not null ? now : null,
                        replay?.Info.DurationSeconds);
                }

                // ライブ処理は短く待つ。動画リプレイは上で動画時刻に同期する。
                if (replay is null) Thread.Sleep(2);
            }
        }
        catch (Exception exception)
        {
            Publish(null, false, false, "計測を開始できませんでした: " + exception.Message, dropped);
        }
        finally
        {
            try
            {
                if (!ocrFinished) ocr?.Finish();
            }
            catch
            {
                // 終了時の後始末なので握りつぶす。
            }

            var finalSnapshot = tracker.InCombat
                ? tracker.Aggregator.Snapshot(NowMs())
                : tracker.Aggregator.Snapshot();
            Publish(finalSnapshot, tracker.InCombat, false,
                WithTimelineStatus(replayCompleted ? "動画リプレイ完了" : "停止中", timeline), dropped,
                replayPath,
                replayCompleted && replay is not null ? checked((long)(replay.Info.DurationSeconds * 1000)) : null,
                replay?.Info.DurationSeconds);

            // ネイティブ OCR セッションの破棄で frames.jsonl のハンドルを先に閉じる。
            ocr?.Dispose();
            ocr = null;
            if (timeline is not null)
            {
                var timelineError = CompleteTimelineSession(timeline);
                timeline = null;
                if (!string.IsNullOrEmpty(timelineError))
                {
                    Publish(null, false, false,
                        "タイムラインログの保存に失敗しました: " + timelineError, dropped);
                }
            }
            debugLogs?.Dispose();
            if (video is not null)
            {
                try
                {
                    video.Finish();
                }
                catch (Exception exception) when (
                    exception is IOException or InvalidOperationException or Win32Exception)
                {
                    Publish(null, false, false, "デバッグ動画の保存に失敗しました: " + exception.Message, dropped);
                }
                finally
                {
                    video.Dispose();
                }
            }

            replay?.Dispose();
            source?.Dispose();
            client?.Dispose();

            lock (_gate)
            {
                if (ReferenceEquals(_thread, Thread.CurrentThread))
                {
                    _thread = null;
                    _cancellation = null;
                }
            }
        }
    }

    private static int Feed(
        BattleLogParser parser,
        EncounterTracker tracker,
        LogRecord record,
        string? localPlayerName,
        NameAnonymizer actorNames,
        DebugLogWriter? debugLogs,
        TimelineSessionRecorder? timeline)
    {
        var damageEvents = 0;
        foreach (var parsed in parser.Parse(record))
        {
            var combatEvent = CanonicalizeSource(parsed, actorNames);
            timeline?.AppendAsync(combatEvent, CancellationToken.None).GetAwaiter().GetResult();
            tracker.Pets.TryRegisterOwnerFromCast(combatEvent);
            if (!DpsDamagePolicy.ShouldInclude(combatEvent, localPlayerName))
            {
                continue;
            }

            if (combatEvent.Type == CombatEventType.Damage)
            {
                damageEvents++;
            }

            debugLogs?.WriteDpsInput(combatEvent);
            tracker.Add(combatEvent);
        }

        return damageEvents;
    }

    private static string? CompleteTimelineSession(TimelineSessionRecorder? timeline)
    {
        if (timeline is null) return null;

        string? error = timeline.FailureMessage;
        try
        {
            timeline.CompleteAsync().GetAwaiter().GetResult();
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            error ??= exception.Message;
        }
        finally
        {
            try
            {
                timeline.DisposeAsync().AsTask().GetAwaiter().GetResult();
            }
            catch (Exception exception) when (
                exception is IOException or UnauthorizedAccessException or InvalidOperationException)
            {
                error ??= exception.Message;
            }
        }
        return error;
    }

    private static CombatEvent CanonicalizeSource(CombatEvent combatEvent, NameAnonymizer actorNames)
    {
        if (string.IsNullOrWhiteSpace(combatEvent.Source) ||
            PetRegistry.IsDefaultPet(combatEvent.Source))
        {
            return combatEvent;
        }

        var source = ActorIdentity.Parse(combatEvent.Source);
        if (source.IsEmpty) return combatEvent;
        var canonicalName = actorNames.Canonicalize(source.Name, source.World);
        if (canonicalName is null) return combatEvent;
        var canonicalSource = source.HasWorld
            ? canonicalName + ActorIdentity.WorldSeparator + source.World
            : canonicalName;
        if (string.Equals(canonicalSource, combatEvent.Source, StringComparison.Ordinal))
        {
            return combatEvent;
        }

        return new CombatEvent
        {
            Type = combatEvent.Type,
            Source = canonicalSource,
            Target = combatEvent.Target,
            Action = combatEvent.Action,
            Value = combatEvent.Value,
            DamageType = combatEvent.DamageType,
            Resource = combatEvent.Resource,
            IsCritical = combatEvent.IsCritical,
            IsDirectHit = combatEvent.IsDirectHit,
            IsParried = combatEvent.IsParried,
            ModifierPercent = combatEvent.ModifierPercent,
            TimestampMs = combatEvent.TimestampMs,
            RawText = combatEvent.RawText,
            Uncertain = combatEvent.Uncertain,
            Notes = combatEvent.Notes,
        };
    }

    private static string WithTimelineStatus(string status, TimelineSessionRecorder? timeline) =>
        timeline?.FailureMessage is { Length: > 0 } message
            ? $"{status} ／ タイムラインログの保存を停止しました: {message}"
            : status;

    private void Publish(DpsSnapshot? snapshot, bool inCombat, bool isRunning, string status, ulong dropped,
        string? replayPath = null, long? replayPositionMs = null, double? replayDurationSeconds = null) =>
        Updated?.Invoke(this, new MeterUpdate(snapshot, inCombat, isRunning, status, dropped,
            replayPath, replayPositionMs, replayDurationSeconds));
}
