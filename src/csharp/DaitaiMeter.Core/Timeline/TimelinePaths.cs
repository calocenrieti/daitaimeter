namespace DaitaiMeter.Core.Timeline;

/// <summary>Filesystem locations used by the timeline data layer.</summary>
public static class TimelinePaths
{
    public static string RootDirectory => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DaitaiMeter",
        "timeline");

    public static string TemporaryDirectory => Path.Combine(RootDirectory, "temporary");

    public static string DatabasePath => Path.Combine(RootDirectory, "timeline.db");
}
