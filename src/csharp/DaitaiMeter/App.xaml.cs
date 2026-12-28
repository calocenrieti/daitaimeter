using Microsoft.UI.Xaml;

namespace DaitaiMeter;

public partial class App : Application
{
    private Window? _window;

    public App()
    {
        InitializeComponent();
        UnhandledException += OnUnhandledException;
    }

    /// <summary>保存済みテーマを現在のウィンドウへ適用する。</summary>
    public static void ApplyTheme(string mode) => MainWindow.Instance?.ApplyTheme(mode);

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        // Windows ML の探索とエンジンの準備は時間がかかるので、画面を出してから裏で進める。
        Services.OcrStartup.Start();

        _window = new MainWindow();
        _window.Activate();
    }

    private static void OnUnhandledException(object sender, Microsoft.UI.Xaml.UnhandledExceptionEventArgs e)
    {
        try
        {
            var path = Path.Combine(Path.GetTempPath(), "DaitaiMeter-crash.log");
            File.AppendAllText(path, $"[{DateTimeOffset.Now:O}] {e.Message}{Environment.NewLine}{e.Exception}{Environment.NewLine}");
        }
        catch
        {
            // ログ出力自体の失敗は無視する。
        }
    }
}
