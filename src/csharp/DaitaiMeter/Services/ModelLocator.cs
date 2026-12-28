namespace DaitaiMeter.Services;

/// <summary>ONNX モデルの置き場所を探す。</summary>
internal static class ModelLocator
{
    private const string MarkerFile = "best_fp16.onnx";

    /// <summary>モデルのディレクトリを決める。</summary>
    /// <returns>見つかったディレクトリ。見つからなければ <see langword="null"/>。</returns>
    public static string? Resolve()
    {
        var local = Path.Combine(AppContext.BaseDirectory, "model");
        if (HasModels(local))
        {
            return local;
        }

        // 開発中はビルド出力からリポジトリの model まで辿る。
        var directory = new DirectoryInfo(AppContext.BaseDirectory);
        for (var depth = 0; depth < 8 && directory is not null; depth++, directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "model");
            if (HasModels(candidate))
            {
                return candidate;
            }
        }

        return null;
    }

    private static bool HasModels(string directory) =>
        Directory.Exists(directory) && File.Exists(Path.Combine(directory, MarkerFile));
}
