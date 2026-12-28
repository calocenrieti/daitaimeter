using System.Text.Json;
using System.Text.Json.Serialization;

namespace DaitaiMeter.Core;

/// <summary>
/// 設定を JSON ファイルに保存し、次回起動時に読み直す。
/// </summary>
/// <remarks>
/// <c>%LOCALAPPDATA%\DaitaiMeter\settings.json</c> に置く。
/// MSIX でパッケージ化した場合もこのパスは仮想化されないので、パッケージ版と非パッケージ版で設定を共有できる。
/// 壊れたファイルを読んだ場合は既定値に戻し、例外は投げない。
/// </remarks>
public sealed class SettingsStore
{
    private static readonly JsonSerializerOptions SerializerOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        ReadCommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    /// <summary>設定を置くディレクトリ。</summary>
    public static string DefaultDirectory => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DaitaiMeter");

    /// <summary>設定ファイルの既定の場所。</summary>
    public static string DefaultPath => Path.Combine(DefaultDirectory, "settings.json");

    /// <summary>保存先を指定して作る。</summary>
    /// <param name="filePath">設定ファイル。省略すると <see cref="DefaultPath"/>。</param>
    public SettingsStore(string? filePath = null) => FilePath = filePath ?? DefaultPath;

    /// <summary>設定ファイルの場所。</summary>
    public string FilePath { get; }

    /// <summary>設定を読み込む。無い、または壊れていれば既定値を返す。</summary>
    /// <returns>読み込んだ設定。</returns>
    public AppSettings Load()
    {
        try
        {
            if (!File.Exists(FilePath))
            {
                return new AppSettings();
            }

            var json = File.ReadAllText(FilePath);
            var settings = JsonSerializer.Deserialize<AppSettings>(json, SerializerOptions) ?? new AppSettings();
            settings.Normalize();
            return settings;
        }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException or JsonException)
        {
            return new AppSettings();
        }
    }

    /// <summary>設定を書き出す。書き込み中に落ちても壊れないよう、一時ファイル経由で置き換える。</summary>
    /// <param name="settings">保存する設定。</param>
    public void Save(AppSettings settings)
    {
        ArgumentNullException.ThrowIfNull(settings);
        settings.Normalize();

        var directory = Path.GetDirectoryName(FilePath);
        if (!string.IsNullOrEmpty(directory))
        {
            Directory.CreateDirectory(directory);
        }

        var json = JsonSerializer.Serialize(settings, SerializerOptions);
        var temporary = FilePath + ".tmp";
        File.WriteAllText(temporary, json);
        File.Move(temporary, FilePath, overwrite: true);
    }
}
