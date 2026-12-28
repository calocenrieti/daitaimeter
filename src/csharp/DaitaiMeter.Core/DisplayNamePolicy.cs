namespace DaitaiMeter.Core;

/// <summary>
/// 表示名を変更できるかどうかの判定。
/// </summary>
/// <remarks>
/// 表示名を変えると匿名の意味が薄れるため、変更には
/// <see cref="Cooldown"/> の待ち時間を置く。初回の設定は待たずにできる。
/// 同じ値を入れ直すのは変更ではないので、待ち時間も更新しない。
/// </remarks>
public static class DisplayNamePolicy
{
    /// <summary>変更できるようになるまでの待ち時間。</summary>
    public static readonly TimeSpan Cooldown = TimeSpan.FromHours(24);

    /// <summary>いま変更できるか。</summary>
    /// <param name="settings">判定する設定。</param>
    /// <param name="nowUtc">現在時刻 (UTC)。</param>
    /// <param name="remaining">待つ必要がある残り時間。変更できるなら <see cref="TimeSpan.Zero"/>。</param>
    /// <param name="enforceCooldown">クールダウンを適用するなら <see langword="true"/>。</param>
    /// <returns>変更できるなら <see langword="true"/>。</returns>
    public static bool CanChange(
        AppSettings settings,
        DateTimeOffset nowUtc,
        out TimeSpan remaining,
        bool enforceCooldown = true)
    {
        ArgumentNullException.ThrowIfNull(settings);
        remaining = Remaining(settings, nowUtc, enforceCooldown);
        return remaining <= TimeSpan.Zero;
    }

    /// <summary>待つ必要がある残り時間。</summary>
    /// <param name="settings">判定する設定。</param>
    /// <param name="nowUtc">現在時刻 (UTC)。</param>
    /// <param name="enforceCooldown">クールダウンを適用するなら <see langword="true"/>。</param>
    /// <returns>待ち時間。変更できるなら <see cref="TimeSpan.Zero"/>。</returns>
    public static TimeSpan Remaining(
        AppSettings settings,
        DateTimeOffset nowUtc,
        bool enforceCooldown = true)
    {
        ArgumentNullException.ThrowIfNull(settings);

        if (!enforceCooldown || settings.DisplayNameChangedAtUtc is not { } changedAt)
        {
            return TimeSpan.Zero;
        }

        var elapsed = nowUtc - changedAt;
        if (elapsed >= Cooldown)
        {
            return TimeSpan.Zero;
        }

        return elapsed < TimeSpan.Zero ? Cooldown : Cooldown - elapsed;
    }

    /// <summary>表示名を変更する。待ち時間が残っていれば何もしない。</summary>
    /// <param name="settings">書き換える設定。</param>
    /// <param name="newName">新しい表示名。空なら未登録に戻す。</param>
    /// <param name="nowUtc">現在時刻 (UTC)。</param>
    /// <param name="remaining">待つ必要がある残り時間。変更できたなら <see cref="TimeSpan.Zero"/>。</param>
    /// <param name="enforceCooldown">クールダウンを適用するなら <see langword="true"/>。</param>
    /// <returns>変更したら <see langword="true"/>。同じ値だった場合も <see langword="true"/>。</returns>
    public static bool TrySetDisplayName(
        AppSettings settings,
        string? newName,
        DateTimeOffset nowUtc,
        out TimeSpan remaining,
        bool enforceCooldown = true)
    {
        ArgumentNullException.ThrowIfNull(settings);

        var normalized = NameNormalizer.Normalize(newName);
        var next = normalized.Length == 0 ? null : normalized;

        if (string.Equals(next, settings.DisplayName, StringComparison.Ordinal))
        {
            remaining = TimeSpan.Zero;
            return true;
        }

        if (!CanChange(settings, nowUtc, out remaining, enforceCooldown))
        {
            return false;
        }

        settings.DisplayName = next;
        settings.DisplayNameChangedAtUtc = nowUtc;
        remaining = TimeSpan.Zero;
        return true;
    }

    /// <summary>残り時間を「あと 3 時間 12 分」の形にする。</summary>
    /// <param name="remaining">残り時間。</param>
    /// <returns>表示用の文字列。</returns>
    public static string FormatRemaining(TimeSpan remaining)
    {
        if (remaining <= TimeSpan.Zero)
        {
            return "変更できます";
        }

        var hours = (int)remaining.TotalHours;
        var minutes = remaining.Minutes;
        if (hours > 0)
        {
            return minutes > 0 ? $"あと {hours} 時間 {minutes} 分" : $"あと {hours} 時間";
        }

        return minutes > 0 ? $"あと {minutes} 分" : "あと 1 分未満";
    }
}
