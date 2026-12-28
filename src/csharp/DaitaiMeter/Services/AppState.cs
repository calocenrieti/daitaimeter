using DaitaiMeter.Core;

namespace DaitaiMeter.Services;

/// <summary>
/// アプリ全体で 1 つだけ持つ状態。設定と名前の置き換えをここに集める。
/// </summary>
/// <remarks>
/// <see cref="Anonymizer"/> は状態を持つので UI スレッドからだけ触る。
/// 集計スレッドは匿名化前の生の集計結果だけを渡す。
/// </remarks>
internal static class AppState
{
    private static int _autoStartClaimed;

    /// <summary>設定の保存先。</summary>
    public static SettingsStore Store { get; } = new();

    /// <summary>読み込んだ設定。</summary>
    public static AppSettings Settings { get; private set; } = Store.Load();

    /// <summary>名前の置き換え。登録名は設定と同期させる。</summary>
    public static NameAnonymizer Anonymizer { get; } = new() { RegisteredName = Settings.DisplayName };

    /// <summary>計測エンジン。</summary>
    public static MeterEngine Engine { get; } = new();

    /// <summary>Debug ビルドでだけデバッグ機能を有効にする。</summary>
    public static bool DebugFeaturesEnabled
    {
        get
        {
#if DEBUG
            return true;
#else
            return false;
#endif
        }
    }

    /// <summary>表示名を匿名化するか。Release ビルドでは常に有効。</summary>
    public static bool ShouldAnonymizePlayers =>
        !DebugFeaturesEnabled || !Settings.DisablePlayerAnonymization;

    /// <summary>このプロセスで最初の自動計測開始を処理するか。</summary>
    public static bool TryClaimAutoStart() => Interlocked.Exchange(ref _autoStartClaimed, 1) == 0;

    /// <summary>設定を保存したときに上がる。</summary>
    public static event EventHandler? SettingsSaved;

    /// <summary>設定を保存し、変更を通知する。</summary>
    public static void Save()
    {
        Store.Save(Settings);
        Anonymizer.RegisteredName = Settings.DisplayName;
        SettingsSaved?.Invoke(null, EventArgs.Empty);
    }
}
