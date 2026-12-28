using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;

namespace DaitaiMeter;

/// <summary>
/// XAML 生成の Main を無効化して自前で起動する（アンパッケージ配布のため）。
/// </summary>
public static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        WinRT.ComWrappersSupport.InitializeComWrappers();
        Application.Start(callbackParams =>
        {
            SynchronizationContext.SetSynchronizationContext(
                new DispatcherQueueSynchronizationContext(DispatcherQueue.GetForCurrentThread()));
            _ = new App();
        });
    }
}
