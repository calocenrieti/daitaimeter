using System.Runtime.InteropServices;
using DaitaiMeter.Core;
using DaitaiMeter.Services;
using DaitaiMeter.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;
using Windows.UI;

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

    public MainWindow()
    {
        InitializeComponent();
        Instance = this;
        Title = AppLinks.AppName;
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "Assets", "daitaimeter.ico"));
        ApplyTheme(AppState.Settings.ThemeMode);

        RestoreWindowSize();
        ApplyAlwaysOnTop(AppState.Settings.AlwaysOnTop);

        Nav.SelectedItem = Nav.MenuItems[0];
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
        var background = new SolidColorBrush(dark ? Color.FromArgb(255, 24, 24, 27) : Color.FromArgb(255, 250, 250, 252));
        var paneBackground = new SolidColorBrush(dark ? Color.FromArgb(255, 30, 30, 34) : Color.FromArgb(255, 245, 245, 248));
        var foreground = new SolidColorBrush(dark ? Color.FromArgb(255, 245, 245, 245) : Color.FromArgb(255, 24, 24, 28));

        Nav.RequestedTheme = theme;
        Nav.Background = background;
        Nav.Foreground = foreground;
        Nav.Resources["NavigationViewDefaultPaneBackground"] = paneBackground;
        Nav.Resources["NavigationViewTopPaneBackground"] = paneBackground;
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
        Nav.SelectedItem = Nav.MenuItems[1];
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

    private void OnSelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        var tag = (args.SelectedItemContainer as NavigationViewItem)?.Tag as string;
        var page = tag == "settings" ? typeof(SettingsPage) : typeof(DpsPage);
        if (ContentFrame.CurrentSourcePageType != page)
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
        AppState.Engine.Stop();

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
