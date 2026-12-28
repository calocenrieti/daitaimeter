using DaitaiMeter.Core;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class DisplayNamePolicyTests
{
    private static readonly DateTimeOffset Now = new(2024, 6, 7, 12, 0, 0, TimeSpan.Zero);

    [TestMethod]
    public void CanChange_IsTrueBeforeFirstSet()
    {
        var settings = new AppSettings();

        Assert.IsTrue(DisplayNamePolicy.CanChange(settings, Now, out var remaining));
        Assert.AreEqual(TimeSpan.Zero, remaining);
    }

    [TestMethod]
    public void TrySetDisplayName_RecordsTimestampOnFirstSet()
    {
        var settings = new AppSettings();

        Assert.IsTrue(DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _));
        Assert.AreEqual("Calocen Rieti", settings.DisplayName);
        Assert.AreEqual(Now, settings.DisplayNameChangedAtUtc);
    }

    [TestMethod]
    public void TrySetDisplayName_BlocksSecondChangeWithinCooldown()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        var later = Now.AddHours(1);
        Assert.IsFalse(DisplayNamePolicy.TrySetDisplayName(settings, "Calm Vincent", later, out var remaining));
        Assert.AreEqual("Calocen Rieti", settings.DisplayName);
        Assert.AreEqual(TimeSpan.FromHours(23), remaining);
    }

    [TestMethod]
    public void TrySetDisplayName_AllowsImmediateChangeWhenCooldownIsDisabled()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        var later = Now.AddMinutes(1);
        Assert.IsTrue(DisplayNamePolicy.TrySetDisplayName(
            settings,
            "Calm Vincent",
            later,
            out var remaining,
            enforceCooldown: false));
        Assert.AreEqual("Calm Vincent", settings.DisplayName);
        Assert.AreEqual(later, settings.DisplayNameChangedAtUtc);
        Assert.AreEqual(TimeSpan.Zero, remaining);
    }

    [TestMethod]
    public void TrySetDisplayName_AllowsChangeAfterCooldown()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        var later = Now.AddHours(24);
        Assert.IsTrue(DisplayNamePolicy.TrySetDisplayName(settings, "Calm Vincent", later, out var remaining));
        Assert.AreEqual("Calm Vincent", settings.DisplayName);
        Assert.AreEqual(later, settings.DisplayNameChangedAtUtc);
        Assert.AreEqual(TimeSpan.Zero, remaining);
    }

    [TestMethod]
    public void TrySetDisplayName_TreatsSameValueAsNoOp()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        var later = Now.AddMinutes(5);
        Assert.IsTrue(DisplayNamePolicy.TrySetDisplayName(settings, "  Calocen   Rieti ", later, out _));
        Assert.AreEqual(Now, settings.DisplayNameChangedAtUtc);
    }

    [TestMethod]
    public void TrySetDisplayName_BlocksClearingWithinCooldown()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        Assert.IsFalse(DisplayNamePolicy.TrySetDisplayName(settings, null, Now.AddHours(2), out _));
        Assert.AreEqual("Calocen Rieti", settings.DisplayName);
    }

    [TestMethod]
    public void TrySetDisplayName_AllowsClearingAfterCooldown()
    {
        var settings = new AppSettings();
        DisplayNamePolicy.TrySetDisplayName(settings, "Calocen Rieti", Now, out _);

        Assert.IsTrue(DisplayNamePolicy.TrySetDisplayName(settings, "   ", Now.AddDays(2), out _));
        Assert.IsNull(settings.DisplayName);
    }

    [TestMethod]
    public void Remaining_KeepsFullCooldownWhenClockWentBackwards()
    {
        // 時計を戻せば待ち時間を飛ばせる、ということにならないようにする。
        var settings = new AppSettings { DisplayNameChangedAtUtc = Now };

        Assert.AreEqual(DisplayNamePolicy.Cooldown, DisplayNamePolicy.Remaining(settings, Now.AddHours(-5)));
    }

    [DataTestMethod]
    [DataRow(0, 0, "変更できます")]
    [DataRow(0, 30, "あと 30 分")]
    [DataRow(3, 0, "あと 3 時間")]
    [DataRow(3, 12, "あと 3 時間 12 分")]
    public void FormatRemaining_ProducesReadableText(int hours, int minutes, string expected)
    {
        Assert.AreEqual(expected, DisplayNamePolicy.FormatRemaining(new TimeSpan(hours, minutes, 0)));
    }

    [TestMethod]
    public void FormatRemaining_HandlesSubMinuteRemainder()
    {
        Assert.AreEqual("あと 1 分未満", DisplayNamePolicy.FormatRemaining(TimeSpan.FromSeconds(20)));
    }
}
