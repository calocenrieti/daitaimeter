using System.Runtime.InteropServices;
using DaitaiMeter.Core;
using DaitaiMeter.Core.Timeline;
using DaitaiMeter.Dialogs;
using DaitaiMeter.Services;
using Ff14Dps.Capture;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace DaitaiMeter.Views;

/// <summary>設定の画面。変更はその場で保存し、次回起動時に読み直す。</summary>
public sealed partial class SettingsPage : Page
{
    private bool _loading = true;
    private IntPtr _targetWindow = IntPtr.Zero;
    private DispatcherTimer? _cooldownTimer;

    public SettingsPage()
    {
        InitializeComponent();
        LoadSettings();
        _loading = false;

        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        _cooldownTimer ??= new DispatcherTimer { Interval = TimeSpan.FromSeconds(30) };
        _cooldownTimer.Tick -= OnCooldownTick;
        _cooldownTimer.Tick += OnCooldownTick;
        _cooldownTimer.Start();
        UpdateDisplayNameStatus();

        OcrStartup.Changed -= OnOcrStartupChanged;
        OcrStartup.Changed += OnOcrStartupChanged;
        GpuReportText.Text = OcrStartup.Report;
    }

    private async void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _cooldownTimer?.Stop();
        OcrStartup.Changed -= OnOcrStartupChanged;
        await RegionPicker.HidePreviewAsync();
    }

    private void OnOcrStartupChanged(object? sender, EventArgs e) =>
        DispatcherQueue.TryEnqueue(() => GpuReportText.Text = OcrStartup.Report);

    private void OnCooldownTick(object? sender, object e) => UpdateDisplayNameStatus();

    private void LoadSettings()
    {
        var settings = AppState.Settings;
        var region = settings.CaptureRegion;

        RegionXBox.Value = region.X;
        RegionYBox.Value = region.Y;
        RegionWidthBox.Value = region.Width;
        RegionHeightBox.Value = region.Height;
        FpsBox.Value = settings.CaptureFps;
        EncounterIdleTimeoutBox.Value = settings.EncounterIdleTimeoutSeconds;
        BackgroundTransparencySlider.Value = settings.BackgroundTransparencyPercent;
        BackgroundTransparencyText.Text = $"{settings.BackgroundTransparencyPercent}%";
        PreviewRegionToggle.IsEnabled = region.IsConfigured;
        DisplayNameBox.Text = settings.DisplayName ?? string.Empty;
        ShowDetailsCheck.IsChecked = settings.ShowDetails;
        SaveTimelineLogsCheck.IsChecked = settings.SaveTimelineLogs;
        TimelineTemporarySessionCountBox.Value = settings.TimelineTemporarySessionCount;
        TimelineLogDirectoryText.Text = $"保存先: {TimelinePaths.RootDirectory}";
        SaveRawLogsCheck.IsChecked = settings.SaveRawLogs;
        SaveDpsCalculationTextCheck.IsChecked = settings.SaveDpsCalculationText;
        SaveDebugVideoCheck.IsChecked = settings.SaveDebugVideo;
        OcrCropMarginBox.Value = settings.OcrCropMargin;
        DisablePlayerAnonymizationCheck.IsChecked = settings.DisablePlayerAnonymization;
        DebugLogDirectoryText.Text = $"保存先: {DebugLogWriter.DebugDirectory}";
        DebugSettingsCard.Visibility = AppState.DebugFeaturesEnabled ? Visibility.Visible : Visibility.Collapsed;
        VersionText.Text = $"{AppLinks.AppName} {AppVersion.Display}";

        UpdateDisplayNameStatus();
    }

    private void OnRegionChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        SaveRegion();
    }

    private void OnFpsChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.CaptureFps = Math.Clamp(
            ToInt(FpsBox.Value),
            AppSettings.MinCaptureFps,
            AppSettings.MaxCaptureFps);
        AppState.Save();
    }

    private void OnEncounterIdleTimeoutChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.EncounterIdleTimeoutSeconds = Math.Clamp(
            ToInt(EncounterIdleTimeoutBox.Value),
            AppSettings.MinEncounterIdleTimeoutSeconds,
            AppSettings.MaxEncounterIdleTimeoutSeconds);
        AppState.Save();
    }

    private void OnBackgroundTransparencyChanged(
        object sender,
        Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        var percent = Math.Clamp(
            (int)Math.Round(BackgroundTransparencySlider.Value),
            0,
            AppSettings.MaxBackgroundTransparencyPercent);
        BackgroundTransparencyText.Text = $"{percent}%";
        AppState.Settings.BackgroundTransparencyPercent = percent;
        AppState.Save();
        App.ApplyTheme(AppState.Settings.ThemeMode);
    }

    private async void OnRefreshGpuClick(object sender, RoutedEventArgs e)
    {
        GpuReportText.Text = "GPU を調べています…";
        await OcrStartup.Refresh();
        GpuReportText.Text = OcrStartup.Report;
    }

    private void OnFindWindowClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var windows = CaptureClient.GetWindows();
            if (windows.Length == 0)
            {
                _targetWindow = IntPtr.Zero;
                PickRegionButton.IsEnabled = false;
                PreviewRegionToggle.IsChecked = false;
                WindowStatusText.Text = "FF14 のウィンドウが見つかりません。ゲームを起動してから試してください。";
                return;
            }

            _targetWindow = windows[0].Hwnd;
            if (GetClientRect(_targetWindow, out var rect))
            {
                PickRegionButton.IsEnabled = true;
                PreviewRegionToggle.IsEnabled = AppState.Settings.CaptureRegion.IsConfigured;
                WindowStatusText.Text =
                    $"見つかりました（{rect.Right - rect.Left} x {rect.Bottom - rect.Top}）。" +
                    "「範囲をマウスで選ぶ」でドラッグするか、2 回クリックして範囲を決められます。";
            }
            else
            {
                PickRegionButton.IsEnabled = false;
                WindowStatusText.Text = "見つかりましたが、大きさを取得できませんでした。";
            }
        }
        catch (Exception exception)
        {
            _targetWindow = IntPtr.Zero;
            PickRegionButton.IsEnabled = false;
            WindowStatusText.Text = "ウィンドウを調べられませんでした: " + exception.Message;
        }
    }

    private async void OnPickRegionClick(object sender, RoutedEventArgs e)
    {
        if (_targetWindow == IntPtr.Zero)
        {
            return;
        }

        PreviewRegionToggle.IsChecked = false;
        await RegionPicker.HidePreviewAsync();
        PickRegionButton.IsEnabled = false;
        try
        {
            // 選択中はゲームを見ながら決めたいので、FF14 を手前に出す。
            SetForegroundWindow(_targetWindow);
            var picked = await RegionPicker.PickAsync(_targetWindow);
            if (picked is not { } rect)
            {
                WindowStatusText.Text = "範囲の選択を取りやめました。";
                return;
            }

            _loading = true;
            RegionXBox.Value = rect.X;
            RegionYBox.Value = rect.Y;
            RegionWidthBox.Value = rect.Width;
            RegionHeightBox.Value = rect.Height;
            _loading = false;

            SaveRegion();
            WindowStatusText.Text = $"範囲を {rect.Width} x {rect.Height} にしました。";
        }
        catch (Exception exception)
        {
            WindowStatusText.Text = "範囲を選べませんでした: " + exception.Message;
        }
        finally
        {
            PickRegionButton.IsEnabled = _targetWindow != IntPtr.Zero;
        }
    }

    private async void OnPreviewRegionClick(object sender, RoutedEventArgs e)
    {
        if (PreviewRegionToggle.IsChecked != true)
        {
            await RegionPicker.HidePreviewAsync();
            return;
        }

        if (_targetWindow == IntPtr.Zero)
        {
            _targetWindow = CaptureClient.GetWindows().FirstOrDefault().Hwnd;
        }

        var region = AppState.Settings.CaptureRegion;
        if (_targetWindow == IntPtr.Zero || !region.IsConfigured || !await RegionPicker.ShowPreviewAsync(
            _targetWindow,
            new Windows.Graphics.RectInt32(region.X, region.Y, region.Width, region.Height)))
        {
            PreviewRegionToggle.IsChecked = false;
            WindowStatusText.Text = _targetWindow == IntPtr.Zero
                ? "先に FF14 のウィンドウを探してください。"
                : "現在のキャプチャ範囲を表示できませんでした。";
        }
    }

    private void SaveRegion()
    {
        var region = AppState.Settings.CaptureRegion;
        var wasConfigured = region.IsConfigured;
        region.X = ToInt(RegionXBox.Value);
        region.Y = ToInt(RegionYBox.Value);
        region.Width = Math.Max(0, ToInt(RegionWidthBox.Value));
        region.Height = Math.Max(0, ToInt(RegionHeightBox.Value));
        PreviewRegionToggle.IsEnabled = region.IsConfigured;
        if (PreviewRegionToggle.IsChecked == true)
        {
            PreviewRegionToggle.IsChecked = false;
            _ = RegionPicker.HidePreviewAsync();
        }
        AppState.Save();
        if (!wasConfigured && region.IsConfigured)
        {
            _ = OcrStartup.Refresh();
        }
    }

    private void OnSaveDisplayNameClick(object sender, RoutedEventArgs e)
    {
        if (!            DisplayNamePolicy.TrySetDisplayName(
                AppState.Settings,
                DisplayNameBox.Text,
                DateTimeOffset.UtcNow,
                out var remaining,
                !AppState.DebugFeaturesEnabled))

        {
            DisplayNameStatusText.Text = $"表示名を変えられるのは {DisplayNamePolicy.FormatRemaining(remaining)} です。";
            return;
        }

        AppState.Save();
        DisplayNameBox.Text = AppState.Settings.DisplayName ?? string.Empty;
        UpdateDisplayNameStatus();
    }

    private void UpdateDisplayNameStatus()
    {
        var settings = AppState.Settings;
        var remaining = DisplayNamePolicy.Remaining(
            settings,
            DateTimeOffset.UtcNow,
            !AppState.DebugFeaturesEnabled);
        var current = settings.DisplayName is { Length: > 0 } name
            ? $"現在: {name}"
            : "現在: 未登録（全員を匿名で表示）";

        DisplayNameStatusText.Text = remaining > TimeSpan.Zero
            ? $"{current} ／ 次に変えられるのは {DisplayNamePolicy.FormatRemaining(remaining)}"
            : $"{current} ／ いつでも変更できます";

        SaveDisplayNameButton.IsEnabled = remaining <= TimeSpan.Zero;
    }

    private void OnShowDetailsClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.ShowDetails = ShowDetailsCheck.IsChecked == true;
        AppState.Save();
    }

    private void OnSaveTimelineLogsClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.SaveTimelineLogs = SaveTimelineLogsCheck.IsChecked == true;
        AppState.Save();
    }

    private void OnTimelineTemporarySessionCountChanged(
        NumberBox sender,
        NumberBoxValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.TimelineTemporarySessionCount = Math.Clamp(
            ToInt(TimelineTemporarySessionCountBox.Value),
            AppSettings.MinTimelineTemporarySessionCount,
            AppSettings.MaxTimelineTemporarySessionCount);
        AppState.Save();
    }

    private void OnSaveRawLogsClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.SaveRawLogs = SaveRawLogsCheck.IsChecked == true;
        AppState.Save();
    }

    private void OnSaveDpsCalculationTextClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.SaveDpsCalculationText = SaveDpsCalculationTextCheck.IsChecked == true;
        AppState.Save();
    }

    private void OnSaveDebugVideoClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.SaveDebugVideo = SaveDebugVideoCheck.IsChecked == true;
        AppState.Save();
    }

    private void OnOcrCropMarginChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.OcrCropMargin = Math.Clamp(
            ToInt(OcrCropMarginBox.Value),
            AppSettings.MinOcrCropMargin,
            AppSettings.MaxOcrCropMargin);
        AppState.Save();
    }

    private void OnDisablePlayerAnonymizationClick(object sender, RoutedEventArgs e)
    {
        if (_loading)
        {
            return;
        }

        AppState.Settings.DisablePlayerAnonymization = DisablePlayerAnonymizationCheck.IsChecked == true;
        AppState.Save();
    }

    private async void OnReplayClick(object sender, RoutedEventArgs e)
    {
        var picker = new FileOpenPicker();
        InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
        picker.FileTypeFilter.Add(".mp4");
        picker.FileTypeFilter.Add(".mkv");
        picker.FileTypeFilter.Add(".mov");
        picker.FileTypeFilter.Add(".avi");
        var file = await picker.PickSingleFileAsync();
        if (file is not null)
        {
            MainWindow.Instance?.NavigateToReplay(file.Path);
        }
    }

    private async void OnAboutClick(object sender, RoutedEventArgs e) =>
        await InfoDialogs.ShowAboutAsync(XamlRoot);

    private async void OnLicenseClick(object sender, RoutedEventArgs e) =>
        await InfoDialogs.ShowLicenseAsync(XamlRoot);

    private async void OnDonationClick(object sender, RoutedEventArgs e) =>
        await InfoDialogs.OpenAsync(AppLinks.Donation);

    private async void OnGitHubClick(object sender, RoutedEventArgs e) =>
        await InfoDialogs.OpenAsync(AppLinks.GitHub);

    private static int ToInt(double value) => double.IsNaN(value) ? 0 : (int)Math.Round(value);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetClientRect(IntPtr hWnd, out NativeRect rect);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeRect
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }
}
