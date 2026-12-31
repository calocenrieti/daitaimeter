using Microsoft.Windows.BadgeNotifications;

namespace DaitaiMeter.Services;

/// <summary>キャプチャ中の状態をタスクバーのバッジへ反映する。</summary>
internal static class TaskbarBadge
{
    public static void SetBusy(bool busy)
    {
        if (!AppVersion.IsPackaged)
        {
            return;
        }

        if (busy)
        {
            BadgeNotificationManager.Current.SetBadgeAsGlyph(BadgeNotificationGlyph.Busy);
        }
        else
        {
            BadgeNotificationManager.Current.ClearBadge();
        }
    }
}
