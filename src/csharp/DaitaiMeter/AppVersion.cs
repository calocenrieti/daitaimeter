using System.Runtime.InteropServices;
using System.Text;
using Windows.ApplicationModel;

namespace DaitaiMeter;

internal static class AppVersion
{
    private const int ErrorInsufficientBuffer = 122;

    public static string Display => GetPackageVersion() ?? GetAssemblyVersion();

    public static bool IsPackaged
    {
        get
        {
            uint length = 0;
            return GetCurrentPackageFullName(ref length, null) == ErrorInsufficientBuffer;
        }
    }

    private static string? GetPackageVersion()
    {
        if (!IsPackaged)
        {
            return null;
        }

        var version = Package.Current.Id.Version;
        return $"{version.Major}.{version.Minor}.{version.Build}.{version.Revision}";
    }

    private static string GetAssemblyVersion()
    {
        var version = typeof(Program).Assembly.GetName().Version;
        return version?.ToString() ?? throw new InvalidOperationException("The application assembly version is not set.");
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetCurrentPackageFullName(ref uint packageFullNameLength, StringBuilder? packageFullName);
}
