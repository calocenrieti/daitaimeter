using System.Runtime.InteropServices;
using DaitaiMeter.Core;
using DaitaiMeter.Services;
using DaitaiMeter.Views;
using Microsoft.UI.Composition;
using Microsoft.UI.Composition.SystemBackdrops;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;
using Windows.UI;
using WinRT;

namespace DaitaiMeter;

public sealed partial class MainWindow : Window
{
    private const int DefaultWidth = 760;
    private const int DefaultHeight = 600;

    private static readonly IntPtr HwndTopMost = new(-1);
    private static readonly IntPtr HwndNoTopMost = new(-2);
    private const uint SwpNoSize = 0x0001;
    private const uint SwpNoMove = 0x0002;
    private const uint SwpNoActivate = 0x0010;

    private DesktopAcrylicController? _acrylicController;
    private SystemBackdropConfiguration? _acrylicConfiguration;

    public MainWindow()
    {
        InitializeComponent();
        Instance = this;
        TaskbarBadge.SetBusy(false);
        Title = AppLinks.AppName;
        AppTitleText.Text = AppLinks.AppName;
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "Assets", "daitaimeter.ico"));
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);
        ApplyTheme(AppState.Settings.ThemeMode);

        RestoreWindowSize();
        ApplyAlwaysOnTop(AppState.Settings.AlwaysOnTop);
        SyncTitleBarControls();

        Nav.SelectedItem = Nav.MenuItems[0];
        Activated += OnActivated;
        Closed += OnClosed;
    }

    /// <summary>いま開いているウィンドウ。設定画面から最前面表示を切り替えるのに使う。</summary>
    public static MainWindow? Instance { get; private set; }

    /// <summary>ウィンドウのテーマを切り替える。</summary>
    public void ApplyTheme(string mode)
    {
        var theme = mode switch
        {
            "light" => ElementTheme.Light,
            "dark" => ElementTheme.Dark,
            _ => ElementTheme.Default,
        };

        if (Content is FrameworkElement root)
        {
            root.RequestedTheme = theme;
        }

        var dark = mode switch
        {
            "dark" => true,
            "light" => false,
            _ => (Content as FrameworkElement)?.ActualTheme == ElementTheme.Dark,
        };
        var transparency = Math.Clamp(
            AppState.Settings.BackgroundTransparencyPercent,
            0,
            AppSettings.MaxBackgroundTransparencyPercent);
        var backgroundAlpha = (byte)Math.Round(255 * (100 - transparency) / 100.0);
        var background = new SolidColorBrush(dark
            ? Color.FromArgb(backgroundAlpha, 24, 24, 27)
            : Color.FromArgb(backgroundAlpha, 250, 250, 252));
        var paneBackground = new SolidColorBrush(dark
            ? Color.FromArgb(backgroundAlpha, 30, 30, 34)
            : Color.FromArgb(backgroundAlpha, 245, 245, 248));
        UpdateAcrylicBackdrop(transparency, dark);
        var foregroundColor = dark
            ? Color.FromArgb(255, 245, 245, 245)
            : Color.FromArgb(255, 24, 24, 28);
        var foreground = new SolidColorBrush(foregroundColor);
        ApplyCaptionButtonTheme(dark, foregroundColor);

        Nav.RequestedTheme = theme;
        Nav.Background = background;
        Nav.Foreground = foreground;
        AppTitleText.Foreground = foreground;
        if (WindowRoot.FindName("TitleAlwaysOnTopButton") is Control alwaysOnTopButton)
        {
            alwaysOnTopButton.Foreground = foreground;
        }
        if (WindowRoot.FindName("TitleThemeButton") is Control themeButton)
        {
            themeButton.Foreground = foreground;
        }
        if (WindowRoot.FindName("TitleThemeIcon") is FontIcon themeIcon)
        {
            themeIcon.Foreground = foreground;
        }
        WindowRoot.Background = background;
        Nav.Resources["NavigationViewDefaultPaneBackground"] = paneBackground;
        Nav.Resources["NavigationViewTopPaneBackground"] = paneBackground;
        if (transparency > 0)
        {
            var cardBackground = new SolidColorBrush(dark
                ? Color.FromArgb(backgroundAlpha, 43, 43, 46)
                : Color.FromArgb(backgroundAlpha, 255, 255, 255));
            var layerBackground = new SolidColorBrush(dark
                ? Color.FromArgb(backgroundAlpha, 49, 49, 52)
                : Color.FromArgb(backgroundAlpha, 249, 249, 251));
            Nav.Resources["CardBackgroundFillColorDefaultBrush"] = cardBackground;
            Nav.Resources["LayerFillColorDefaultBrush"] = layerBackground;
        }
        else
        {
            Nav.Resources.Remove("CardBackgroundFillColorDefaultBrush");
            Nav.Resources.Remove("LayerFillColorDefaultBrush");
        }
        foreach (var item in Nav.MenuItems.OfType<NavigationViewItem>())
        {
            item.Foreground = foreground;
        }

        ContentFrame.Background = background;
        if (ContentFrame.Content is Control page)
        {
            page.RequestedTheme = theme;
            page.Background = background;
            page.Foreground = foreground;
        }

        SyncTitleBarControls();
    }

    private void ApplyCaptionButtonTheme(bool dark, Color foregroundColor)
    {
        var titleBar = AppWindow.TitleBar;
        titleBar.ButtonForegroundColor = foregroundColor;
        titleBar.ButtonHoverForegroundColor = foregroundColor;
        titleBar.ButtonPressedForegroundColor = foregroundColor;
        titleBar.ButtonInactiveForegroundColor = dark
            ? Color.FromArgb(255, 168, 168, 170)
            : Color.FromArgb(255, 96, 96, 100);
        titleBar.ButtonBackgroundColor = Microsoft.UI.Colors.Transparent;
        titleBar.ButtonHoverBackgroundColor = dark
            ? Color.FromArgb(32, 255, 255, 255)
            : Color.FromArgb(32, 0, 0, 0);
        titleBar.ButtonPressedBackgroundColor = dark
            ? Color.FromArgb(56, 255, 255, 255)
            : Color.FromArgb(56, 0, 0, 0);
        titleBar.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
    }

    private void UpdateAcrylicBackdrop(int transparency, bool dark)
    {
        if (transparency <= 0 || !DesktopAcrylicController.IsSupported())
        {
            _acrylicController?.Dispose();
            _acrylicController = null;
            _acrylicConfiguration = null;
            return;
        }

        DispatcherQueue.EnsureSystemDispatcherQueue();
        var opacity = (100f - transparency) / 100f;
        var tintColor = dark
            ? Color.FromArgb((byte)Math.Round(255 * opacity), 24, 24, 27)
            : Color.FromArgb((byte)Math.Round(255 * opacity), 250, 250, 252);

        if (_acrylicController is null)
        {
            _acrylicConfiguration = new SystemBackdropConfiguration
            {
                IsInputActive = true,
            };
            _acrylicController = new DesktopAcrylicController
            {
                Kind = DesktopAcrylicKind.Base,
            };
            _acrylicController.AddSystemBackdropTarget(this.As<ICompositionSupportsSystemBackdrop>());
        }

        _acrylicConfiguration!.Theme = dark ? SystemBackdropTheme.Dark : SystemBackdropTheme.Light;
        _acrylicConfiguration.IsInputActive = true;
        _acrylicController.TintColor = tintColor;
        _acrylicController.TintOpacity = opacity;
        _acrylicController.LuminosityOpacity = opacity;
        _acrylicController.FallbackColor = tintColor;
        _acrylicController.SetSystemBackdropConfiguration(_acrylicConfiguration);
    }

    private void OnActivated(object sender, WindowActivatedEventArgs args)
    {
        if (_acrylicController is null || _acrylicConfiguration is null) return;

        _acrylicConfiguration.IsInputActive = false;
        _acrylicController.SetSystemBackdropConfiguration(_acrylicConfiguration);
        _acrylicConfiguration.IsInputActive = true;
        _acrylicController.SetSystemBackdropConfiguration(_acrylicConfiguration);
    }

    /// <summary>常に手前に表示するかを切り替える。</summary>
    /// <param name="on">手前に表示するなら <see langword="true"/>。</param>
    public void ApplyAlwaysOnTop(bool on)
    {
        var handle = WinRT.Interop.WindowNative.GetWindowHandle(this);
        SetWindowPos(
            handle,
            on ? HwndTopMost : HwndNoTopMost,
            0,
            0,
            0,
            0,
            SwpNoMove | SwpNoSize | SwpNoActivate);
    }

    /// <summary>動画と個人DPSを並べて確認できるようにデバッグ表示を広げる。</summary>
    public void EnsureReplayLayout()
    {
        var size = AppWindow.Size;
        if (size.Width < 1180 || size.Height < 700)
        {
            AppWindow.Resize(new SizeInt32(Math.Max(size.Width, 1180), Math.Max(size.Height, 700)));
        }
    }

    /// <summary>設定画面を表示する。</summary>
    public void NavigateToSettings()
    {
        Nav.SelectedItem = Nav.MenuItems[2];
    }

    /// <summary>DPS画面へ移動してデバッグ動画のリプレイを開始する。</summary>
    public void NavigateToReplay(string path)
    {
        Nav.SelectedItem = Nav.MenuItems[0];
        if (ContentFrame.Content is DpsPage page)
        {
            page.StartReplay(path);
        }
    }

    private void OnTitleAlwaysOnTopClick(object sender, RoutedEventArgs e)
    {
        var on = (sender as Microsoft.UI.Xaml.Controls.Primitives.ToggleButton)?.IsChecked == true;
        AppState.Settings.AlwaysOnTop = on;
        ApplyAlwaysOnTop(on);
        AppState.Save();
        SyncTitleBarControls();
    }

    private void OnTitleThemeClick(object sender, RoutedEventArgs e)
    {
        var currentTheme = (Content as FrameworkElement)?.ActualTheme;
        AppState.Settings.ThemeMode = currentTheme == ElementTheme.Dark ? "light" : "dark";
        ApplyTheme(AppState.Settings.ThemeMode);
        AppState.Save();
        SyncTitleBarControls();
    }

    private void SyncTitleBarControls()
    {
        var alwaysOnTopButton = WindowRoot.FindName("TitleAlwaysOnTopButton") as Microsoft.UI.Xaml.Controls.Primitives.ToggleButton;
        var themeButton = WindowRoot.FindName("TitleThemeButton") as Button;
        if (alwaysOnTopButton is not null)
        {
            alwaysOnTopButton.IsChecked = AppState.Settings.AlwaysOnTop;
            ToolTipService.SetToolTip(
                alwaysOnTopButton,
                AppState.Settings.AlwaysOnTop ? "最前面表示を解除" : "常に手前に表示");
        }

        var dark = AppState.Settings.ThemeMode switch
        {
            "dark" => true,
            "light" => false,
            _ => (Content as FrameworkElement)?.ActualTheme == ElementTheme.Dark,
        };
        if (WindowRoot.FindName("TitleThemeIcon") is FontIcon themeIcon)
        {
            themeIcon.Glyph = dark ? "\uE706" : "\uE708";
        }
        if (themeButton is not null)
        {
            ToolTipService.SetToolTip(
                themeButton,
                dark ? "ライトテーマに切り替え" : "ダークテーマに切り替え");
        }
    }

    private void OnSelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        var tag = (args.SelectedItemContainer as NavigationViewItem)?.Tag as string;
        if (tag == "timeline")
        {
            if (ContentFrame.Content is not TimelinePage)
            {
                ContentFrame.Content = new TimelinePage();
            }

            ApplyTheme(AppState.Settings.ThemeMode);
            return;
        }

        var page = tag == "settings" ? typeof(SettingsPage) : typeof(DpsPage);
        if (ContentFrame.Content?.GetType() != page)
        {
            ContentFrame.Navigate(page);
        }

        ApplyTheme(AppState.Settings.ThemeMode);
    }

    private void RestoreWindowSize()
    {
        var width = AppState.Settings.WindowWidth ?? DefaultWidth;
        var height = AppState.Settings.WindowHeight ?? DefaultHeight;
        AppWindow.Resize(new SizeInt32((int)width, (int)height));
    }

    private void OnClosed(object sender, WindowEventArgs args)
    {
        Activated -= OnActivated;
        AppState.Engine.Stop();
        TaskbarBadge.SetBusy(false);
        _acrylicController?.Dispose();
        _acrylicController = null;
        _acrylicConfiguration = null;

        var size = AppWindow.Size;
        AppState.Settings.WindowWidth = size.Width;
        AppState.Settings.WindowHeight = size.Height;
        AppState.Save();
        Instance = null;
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowPos(
        IntPtr hWnd,
        IntPtr hWndInsertAfter,
        int x,
        int y,
        int cx,
        int cy,
        uint uFlags);
}
