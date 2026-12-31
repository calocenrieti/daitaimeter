using DaitaiMeter.Core;
using DaitaiMeter.Services;
using DaitaiMeter.ViewModels;
using Ff14Dps.LogProcessing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation.Metadata;
using Windows.Graphics.Capture;
using Windows.Media.Core;
using Windows.Media.Playback;
using Windows.Security.Authorization.AppCapabilityAccess;
using Windows.System;
namespace DaitaiMeter.Views;

/// <summary>DPS メーターの画面。</summary>
public sealed partial class DpsPage : Page
{
    private const double PeakDpsMinimumDurationSeconds = 5.0;

    private readonly List<DpsRowViewModel> _rows = Enumerable.Range(
        0,
        AppSettings.MaxPartySize + 2)
        .Select(_ => new DpsRowViewModel(string.Empty))
        .ToList();
    private readonly Dictionary<string, double> _peakDpsByRow = new(StringComparer.Ordinal);
    private readonly MediaPlayer _replayMediaPlayer = new();
    private DpsSnapshot? _lastSnapshot;
    private bool _showDetails;
    private int _startRequest;
    private int _uiGeneration;
    private long _suppressUpdatesUntilMs;
    private string? _replayPath;

    public DpsPage()
    {
        InitializeComponent();

        RowsRepeater.ItemTransitionProvider = null;
        RowsRepeater.ItemsSource = _rows;
        ReplayPlayer.SetMediaPlayer(_replayMediaPlayer);

        _showDetails = AppState.Settings.ShowDetails;
        DetailsToggle.IsChecked = _showDetails;
        AlwaysOnTopToggle.IsChecked = AppState.Settings.AlwaysOnTop;
        PartySizeTextBox.Text = AppState.Settings.PartySize.ToString();
        CaptureToggle.IsChecked = AppState.Engine.IsRunning;
        TaskbarBadge.SetBusy(AppState.Engine.IsRunning);
        UpdateCaptureButton();
        UpdateToolbarLayout();
        UpdateThemeIcon();

        AppState.Engine.Updated += OnEngineUpdated;
        AppState.SettingsSaved += OnSettingsSaved;
        OcrStartup.Changed += OnOcrStartupChanged;
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        if (AppState.Engine.IsRunning)
        {
            return;
        }

        if (!AppState.Settings.CaptureRegion.IsConfigured)
        {
            SetIdle("キャプチャ範囲が未設定のため待機中です。キャプチャ設定で範囲を選んでください。");
            return;
        }

        if (AppState.TryClaimAutoStart())
        {
            StatusText.Text = "キャプチャ範囲を確認済みです。ログ取得を自動開始しています…";
            StartEngine();
            return;
        }

        SetIdle("計測の準備が既に進行中です。");
    }

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        AppState.Engine.Updated -= OnEngineUpdated;
        AppState.SettingsSaved -= OnSettingsSaved;
        OcrStartup.Changed -= OnOcrStartupChanged;
        _replayMediaPlayer.Pause();
        _replayMediaPlayer.Source = null;
    }

    private void OnEngineUpdated(object? sender, MeterUpdate update)
    {
        var generation = Volatile.Read(ref _uiGeneration);
        DispatcherQueue.TryEnqueue(() =>
        {
            if (generation == Volatile.Read(ref _uiGeneration))
            {
                Apply(update);
            }
        });
    }

    private void OnSettingsSaved(object? sender, EventArgs e)
    {
        _showDetails = AppState.Settings.ShowDetails;
        DetailsToggle.IsChecked = _showDetails;
        AlwaysOnTopToggle.IsChecked = AppState.Settings.AlwaysOnTop;
        PartySizeTextBox.Text = AppState.Settings.PartySize.ToString();
        App.ApplyTheme(AppState.Settings.ThemeMode);
        UpdateThemeIcon();
        Refresh();
    }

    private void OnOcrStartupChanged(object? sender, EventArgs e) =>
        DispatcherQueue.TryEnqueue(() =>
        {
            if (!OcrStartup.Ready.IsCompleted)
            {
                StatusText.Text = OcrStartup.Report;
            }
        });

    private void Apply(MeterUpdate update)
    {
        TaskbarBadge.SetBusy(update.IsRunning);
        CaptureToggle.IsChecked = update.IsRunning;
        UpdateCaptureButton();
        _lastSnapshot = update.Snapshot;
        if (MeterEngine.NowMs() >= Volatile.Read(ref _suppressUpdatesUntilMs))
        {
            Refresh();
        }

        if (update.ReplayPath is not null)
        {
            SyncReplayPlayer(update.ReplayPath, update.ReplayPositionMs, update.IsRunning);
        }

        var status = update.Status;
        if (update.DroppedLogs > 0)
        {
            status += $"（取りこぼし {update.DroppedLogs:N0} 行）";
        }

        if (update.IsRunning && !update.InCombat && status == "計測中")
        {
            status += " ／ 戦闘待ち";
        }

        StatusText.Text = status;
        if (!update.IsRunning)
        {
            SetIdle(status);
        }
    }

    private void Refresh()
    {
        var rows = DpsRowBuilder.Build(
            _lastSnapshot,
            AppState.Anonymizer,
            AppState.ShouldAnonymizePlayers,
            AppState.Settings.PartySize);
        SyncRows(rows);

        SummaryText.Text = rows.HasData
            ? $"計測時間 {FormatDuration(rows.DurationSeconds)} ／ 合計 DPS {rows.TotalDps:N0} ／ 合計ダメージ {rows.TotalDamage:N0}"
            : string.Empty;
    }

    /// <summary>
    /// 行を作り直さずに差分だけ反映する。
    /// </summary>
    /// <remarks>
    /// 毎回作り直すと追加・削除のアニメーションが絶えず走ってしまうので、
    /// 同じ識別子の行は値を書き換え、位置が変わったときだけ <see cref="ObservableCollection{T}.Move"/> する。
    /// </remarks>
    private void SyncRows(DpsRowSet rows)
    {
        var target = new List<DpsRow>(2 + (_showDetails ? rows.Members.Count : 0));
        if (rows.Average is { } average)
        {
            target.Add(average);
        }

        if (rows.Registered is { } registered)
        {
            target.Add(registered);
        }

        if (_showDetails)
        {
            target.AddRange(rows.Members);
        }

        for (var index = 0; index < target.Count; index++)
        {
            var row = target[index];
            var peakDps = _peakDpsByRow.TryGetValue(row.Key, out var previous)
                ? Math.Max(previous, row.Dps)
                : row.Dps;
            if (rows.DurationSeconds < PeakDpsMinimumDurationSeconds)
            {
                peakDps = 0.0;
            }
            else
            {
                _peakDpsByRow[row.Key] = peakDps;
            }

            _rows[index].Update(row, _showDetails, peakDps);
        }

        for (var index = target.Count; index < _rows.Count; index++)
        {
            _rows[index].ClearSlot();
        }
    }

    private static int IndexOf(List<DpsRow> rows, string key)
    {
        for (var index = 0; index < rows.Count; index++)
        {
            if (string.Equals(rows[index].Key, key, StringComparison.Ordinal))
            {
                return index;
            }
        }

        return -1;
    }

    private async void StartEngine()
    {
        if (!AppState.Settings.CaptureRegion.IsConfigured)
        {
            CaptureToggle.IsChecked = false;
            UpdateCaptureButton();
            SetIdle("キャプチャ範囲が設定されていません。設定画面で「範囲をマウスで選ぶ」か座標を入力してください。");
            return;
        }

        var request = ++_startRequest;
        CaptureToggle.IsChecked = true;
        UpdateCaptureButton();
        TaskbarBadge.SetBusy(true);
        ReplayPanel.Visibility = Visibility.Collapsed;
        _replayPath = null;
        ResetDisplay();
        StatusText.Text = "キャプチャを準備しています…";

        // 起動時のエンジン準備と重なると、同じコンパイルを 2 度することになるので待つ。
        if (!OcrStartup.Ready.IsCompleted)
        {
            StatusText.Text = "GPU の準備を待っています…";
            await OcrStartup.Ready;
            if (request != _startRequest) return;
            StatusText.Text = "キャプチャを準備しています…";
        }

        if (AppVersion.IsPackaged &&
            OperatingSystem.IsWindowsVersionAtLeast(10, 0, 20348) &&
            ApiInformation.IsApiContractPresent("Windows.Foundation.UniversalApiContract", 12))
        {
            StatusText.Text = "キャプチャ枠を非表示にする許可を確認しています…";
            var access = await GraphicsCaptureAccess.RequestAccessAsync(GraphicsCaptureAccessKind.Borderless);
            if (request != _startRequest) return;
            if (access != AppCapabilityAccessStatus.Allowed)
            {
                StatusText.Text = "キャプチャ枠を非表示にする許可がないため、通常の枠を表示して計測します。";
            }
        }

        AppState.Engine.Start(AppState.Settings);
    }

    /// <summary>設定画面から選んだデバッグ動画でOCRリプレイを始める。</summary>
    public async void StartReplay(string videoPath)
    {
        var request = ++_startRequest;
        TaskbarBadge.SetBusy(true);
        ResetDisplay();
        StatusText.Text = "動画OCRを準備しています…";
        ReplayPanel.Visibility = Visibility.Visible;
        _replayPath = videoPath;
        MainWindow.Instance?.EnsureReplayLayout();

        if (!OcrStartup.Ready.IsCompleted)
        {
            await OcrStartup.Ready;
            if (request != _startRequest) return;
        }

        AppState.Engine.StartReplay(AppState.Settings, videoPath);
    }

    private void OnCaptureClick(object sender, RoutedEventArgs e)
    {
        if (CaptureToggle.IsChecked == true)
        {
            StartEngine();
            return;
        }

        _startRequest++;
        AppState.Engine.Stop();
        TaskbarBadge.SetBusy(false);
        CaptureToggle.IsChecked = false;
        UpdateCaptureButton();
        StatusText.Text = "キャプチャを停止しました";
    }

    private void OnResetClick(object sender, RoutedEventArgs e)
    {
        AppState.Engine.Reset();
        ResetDisplay();
        StatusText.Text = "ダメージをリセットしました";
    }

    private void OnThemeClick(object sender, RoutedEventArgs e)
    {
        AppState.Settings.ThemeMode = ActualTheme == ElementTheme.Dark ? "light" : "dark";
        App.ApplyTheme(AppState.Settings.ThemeMode);
        AppState.Save();
        UpdateThemeIcon();
    }

    private void UpdateThemeIcon()
    {
        var dark = AppState.Settings.ThemeMode switch
        {
            "dark" => true,
            "light" => false,
            _ => ActualTheme == ElementTheme.Dark,
        };
        if (FindName("ThemeIcon") is FontIcon icon)
        {
            icon.Glyph = dark ? "\uE706" : "\uE708";
        }

        if (FindName("ThemeButton") is Button button)
        {
            ToolTipService.SetToolTip(
                button,
                dark ? "ライトテーマに切り替え" : "ダークテーマに切り替え");
        }
    }

    private void OnDetailsClick(object sender, RoutedEventArgs e)
    {
        _showDetails = DetailsToggle.IsChecked == true;
        AppState.Settings.ShowDetails = _showDetails;
        AppState.Save();
    }

    private void OnAlwaysOnTopClick(object sender, RoutedEventArgs e)
    {
        var on = AlwaysOnTopToggle.IsChecked == true;
        AppState.Settings.AlwaysOnTop = on;
        AppState.Save();
        MainWindow.Instance?.ApplyAlwaysOnTop(on);
    }

    private void OnSizeChanged(object sender, SizeChangedEventArgs e) => UpdateToolbarLayout();

    private void UpdateToolbarLayout()
    {
        var windowWidth = MainWindow.Instance?.AppWindow.Size.Width ?? ActualWidth;
        var visibility = windowWidth < 790 ? Visibility.Collapsed : Visibility.Visible;
        CaptureLabel.Visibility = visibility;
        ResetLabel.Visibility = visibility;
        DetailsLabel.Visibility = visibility;
        PartySizeLabel.Visibility = visibility;
        AlwaysOnTopLabel.Visibility = visibility;
    }

    private void UpdateCaptureButton()
    {
        var running = CaptureToggle.IsChecked == true;
        CaptureIcon.Symbol = running ? Symbol.Stop : Symbol.Play;
        CaptureLabel.Text = running ? "キャプチャ停止" : "キャプチャ開始";
        ToolTipService.SetToolTip(CaptureToggle, CaptureLabel.Text);
    }

    private void OnPartySizeLostFocus(object sender, RoutedEventArgs e) => SavePartySize();

    private void OnPartySizeKeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs e)
    {
        if (e.Key == VirtualKey.Enter)
        {
            SavePartySize();
        }
    }

    private void SavePartySize()
    {
        var partySize = int.TryParse(PartySizeTextBox.Text, out var parsed)
            ? Math.Clamp(parsed, AppSettings.MinPartySize, AppSettings.MaxPartySize)
            : AppSettings.DefaultPartySize;
        PartySizeTextBox.Text = partySize.ToString();
        if (partySize == AppState.Settings.PartySize)
        {
            return;
        }

        AppState.Settings.PartySize = partySize;
        AppState.Save();
        Refresh();
    }

    private void ResetDisplay()
    {
        Interlocked.Increment(ref _uiGeneration);
        Volatile.Write(ref _suppressUpdatesUntilMs, MeterEngine.NowMs() + 500);
        AppState.Anonymizer.Reset();
        _lastSnapshot = null;
        foreach (var row in _rows)
        {
            row.ClearValues();
        }
        _peakDpsByRow.Clear();
        SummaryText.Text = string.Empty;
    }

    private void SetIdle(string status) => StatusText.Text = status;

    private void SyncReplayPlayer(string path, long? positionMs, bool running)
    {
        ReplayPanel.Visibility = Visibility.Visible;
        if (!string.Equals(_replayPath, path, StringComparison.Ordinal) ||
            _replayMediaPlayer.Source is null)
        {
            _replayPath = path;
            _replayMediaPlayer.Source = MediaSource.CreateFromUri(new Uri(path));
        }

        if (positionMs is { } position)
        {
            var target = TimeSpan.FromMilliseconds(position);
            var actual = _replayMediaPlayer.PlaybackSession.Position;
            if (Math.Abs((target - actual).TotalMilliseconds) > 250)
            {
                _replayMediaPlayer.PlaybackSession.Position = target;
            }
        }

        if (running && _replayMediaPlayer.PlaybackSession.PlaybackState != MediaPlaybackState.Playing)
        {
            _replayMediaPlayer.Play();
        }
        else if (!running)
        {
            _replayMediaPlayer.Pause();
        }
    }

    private static string FormatDuration(double seconds)
    {
        var duration = TimeSpan.FromSeconds(Math.Max(0, seconds));
        return duration.TotalHours >= 1
            ? $"{(int)duration.TotalHours}:{duration.Minutes:00}:{duration.Seconds:00}"
            : $"{duration.Minutes}:{duration.Seconds:00}";
    }
}
