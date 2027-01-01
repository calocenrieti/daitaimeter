using DaitaiMeter.Core;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class SettingsStoreTests
{
    private string _directory = string.Empty;
    private string _path = string.Empty;

    [TestInitialize]
    public void Initialize()
    {
        _directory = Path.Combine(Path.GetTempPath(), "DaitaiMeterTests", Guid.NewGuid().ToString("N"));
        _path = Path.Combine(_directory, "settings.json");
    }

    [TestCleanup]
    public void Cleanup()
    {
        if (Directory.Exists(_directory))
        {
            Directory.Delete(_directory, recursive: true);
        }
    }

    [TestMethod]
    public void Load_ReturnsDefaultsWhenFileIsMissing()
    {
        var settings = new SettingsStore(_path).Load();

        Assert.AreEqual(AppSettings.DefaultCaptureFps, settings.CaptureFps);
        Assert.AreEqual(AppSettings.DefaultEncounterIdleTimeoutSeconds, settings.EncounterIdleTimeoutSeconds);
        Assert.AreEqual(AppSettings.DefaultBackgroundTransparencyPercent, settings.BackgroundTransparencyPercent);
        Assert.AreEqual(AppSettings.DefaultPartySize, settings.PartySize);
        Assert.AreEqual(AppSettings.DefaultTimelineTemporarySessionCount, settings.TimelineTemporarySessionCount);
        Assert.IsTrue(settings.SaveTimelineLogs);
        Assert.IsNull(settings.DisplayName);
        Assert.IsFalse(settings.CaptureRegion.IsConfigured);
    }

    [TestMethod]
    public void SaveThenLoad_RoundTripsAllValues()
    {
        var store = new SettingsStore(_path);
        var original = new AppSettings
        {
            CaptureRegion = new CaptureRegionSettings { X = 10, Y = 20, Width = 300, Height = 400 },
            CaptureFps = 30,
            EncounterIdleTimeoutSeconds = 240,
            BackgroundTransparencyPercent = 35,
            OcrCropMargin = 7,
            PartySize = 4,
            DisplayName = "Calocen Rieti",
            DisplayNameChangedAtUtc = new DateTimeOffset(2024, 6, 7, 12, 0, 0, TimeSpan.Zero),
            ShowDetails = true,
            AlwaysOnTop = true,
            ThemeMode = "dark",
            SaveRawLogs = true,
            SaveDpsCalculationText = true,
            SaveTimelineLogs = false,
            TimelineTemporarySessionCount = 12,
            SaveDebugVideo = true,
            DisablePlayerAnonymization = true,
            WindowWidth = 640,
            WindowHeight = 480,
        };

        store.Save(original);
        var loaded = store.Load();

        Assert.AreEqual(10, loaded.CaptureRegion.X);
        Assert.AreEqual(20, loaded.CaptureRegion.Y);
        Assert.AreEqual(300, loaded.CaptureRegion.Width);
        Assert.AreEqual(400, loaded.CaptureRegion.Height);
        Assert.IsTrue(loaded.CaptureRegion.IsConfigured);
        Assert.AreEqual(30, loaded.CaptureFps);
        Assert.AreEqual(240, loaded.EncounterIdleTimeoutSeconds);
        Assert.AreEqual(35, loaded.BackgroundTransparencyPercent);
        Assert.AreEqual(7, loaded.OcrCropMargin);
        Assert.AreEqual(4, loaded.PartySize);
        Assert.AreEqual("Calocen Rieti", loaded.DisplayName);
        Assert.AreEqual(original.DisplayNameChangedAtUtc, loaded.DisplayNameChangedAtUtc);
        Assert.IsTrue(loaded.ShowDetails);
        Assert.IsTrue(loaded.AlwaysOnTop);
        Assert.AreEqual("dark", loaded.ThemeMode);
        Assert.IsTrue(loaded.SaveRawLogs);
        Assert.IsTrue(loaded.SaveDpsCalculationText);
        Assert.IsFalse(loaded.SaveTimelineLogs);
        Assert.AreEqual(12, loaded.TimelineTemporarySessionCount);
        Assert.IsTrue(loaded.SaveDebugVideo);
        Assert.IsTrue(loaded.DisablePlayerAnonymization);
        Assert.AreEqual(640.0, loaded.WindowWidth);
        Assert.AreEqual(480.0, loaded.WindowHeight);
    }

    [TestMethod]
    public void Save_CreatesMissingDirectory()
    {
        var store = new SettingsStore(_path);

        store.Save(new AppSettings());

        Assert.IsTrue(File.Exists(_path));
    }

    [TestMethod]
    public void Load_ReturnsDefaultsForBrokenJson()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, "{ this is not json");

        var settings = new SettingsStore(_path).Load();

        Assert.AreEqual(AppSettings.DefaultCaptureFps, settings.CaptureFps);
    }

    [TestMethod]
    public void Load_ClampsOutOfRangeFps()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "captureFps": 9999 }""");

        Assert.AreEqual(AppSettings.MaxCaptureFps, new SettingsStore(_path).Load().CaptureFps);
    }

    [TestMethod]
    public void Load_MovesVersion1DefaultFpsToTheNewDefault()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "version": 1, "captureFps": 10 }""");

        var settings = new SettingsStore(_path).Load();

        Assert.AreEqual(AppSettings.DefaultCaptureFps, settings.CaptureFps);
        Assert.AreEqual(AppSettings.CurrentVersion, settings.Version);
    }

    [TestMethod]
    public void Load_KeepsAnExplicitFpsFromVersion1()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "version": 1, "captureFps": 15 }""");

        Assert.AreEqual(15, new SettingsStore(_path).Load().CaptureFps);
    }

    [TestMethod]
    public void Load_MovesVersion2DefaultTimeoutToNinetySeconds()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "version": 2, "encounterIdleTimeoutSeconds": 180 }""");

        var settings = new SettingsStore(_path).Load();

        Assert.AreEqual(90, settings.EncounterIdleTimeoutSeconds);
        Assert.AreEqual(AppSettings.CurrentVersion, settings.Version);
    }

    [TestMethod]
    public void Load_KeepsExplicitVersion2Timeout()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "version": 2, "encounterIdleTimeoutSeconds": 240 }""");

        Assert.AreEqual(240, new SettingsStore(_path).Load().EncounterIdleTimeoutSeconds);
    }

    [TestMethod]
    public void Load_ClampsEncounterIdleTimeout()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "encounterIdleTimeoutSeconds": 9999 }""");

        Assert.AreEqual(
            AppSettings.MaxEncounterIdleTimeoutSeconds,
            new SettingsStore(_path).Load().EncounterIdleTimeoutSeconds);
    }

    [TestMethod]
    public void Load_ClampsBackgroundTransparency()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "backgroundTransparencyPercent": 999 }""");

        Assert.AreEqual(
            AppSettings.MaxBackgroundTransparencyPercent,
            new SettingsStore(_path).Load().BackgroundTransparencyPercent);
    }

    [TestMethod]
    public void Load_ClampsOcrCropMargin()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "ocrCropMargin": 99 }""");

        Assert.AreEqual(AppSettings.MaxOcrCropMargin, new SettingsStore(_path).Load().OcrCropMargin);
    }

    [TestMethod]
    public void Load_ClampsPartySize()
    {
        Directory.CreateDirectory(_directory);
        File.WriteAllText(_path, """{ "partySize": 0 }""");

        Assert.AreEqual(AppSettings.MinPartySize, new SettingsStore(_path).Load().PartySize);
    }

    [TestMethod]
    public void Save_LeavesNoTemporaryFileBehind()
    {
        var store = new SettingsStore(_path);

        store.Save(new AppSettings());

        Assert.IsFalse(File.Exists(_path + ".tmp"));
    }

    [TestMethod]
    public void Save_NormalizesDisplayName()
    {
        var store = new SettingsStore(_path);

        store.Save(new AppSettings { DisplayName = "  Calocen   Rieti  " });

        Assert.AreEqual("Calocen Rieti", store.Load().DisplayName);
    }
}
