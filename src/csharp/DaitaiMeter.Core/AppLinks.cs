namespace DaitaiMeter.Core;

/// <summary>アプリから開く外部リンク。</summary>
/// <remarks>
/// リポジトリはまだ無いので、公開したらここだけ差し替えれば済むようにまとめておく。
/// </remarks>
public static class AppLinks
{
    /// <summary>アプリ名。</summary>
    public const string AppName = "だいたいめーたー";

    /// <summary>バージョン表記。</summary>
    public const string Version = "0.1.0";

    /// <summary>GitHub のリポジトリ。</summary>
    public const string GitHub = "https://github.com/calocenrieti/DaitaiMeter";

    /// <summary>不具合報告の窓口。</summary>
    public const string Issues = GitHub + "/issues";

    /// <summary>寄付の窓口。</summary>
    public const string Donation = "https://buymeacoffee.com/calocenrieti";

    /// <summary>作者の連絡先。</summary>
    public const string Twitter = "https://x.com/calcMCalcm";

    /// <summary>FF14 の利用規約 (第三者のツールに関する記述)。</summary>
    public const string Ff14Terms = "https://support.na.square-enix.com/rule.php?id=5382&la=2";

    /// <summary>アプリの説明。</summary>
    public const string Description =
        "FF14 のバトルログを画面から読み取って、だいたいの DPS を表示します。";

    /// <summary>アプリ本体のライセンス。</summary>
    /// <remarks>リポジトリを公開するときに LICENSE ファイルを置き、ここも合わせる。</remarks>
    public const string AppLicense = "MIT License";

    /// <summary>注意書き。</summary>
    public const string Disclaimer =
        "バトルログには DOT / HOT の記録が無く、読み取りも OCR のため確実ではありません。" +
        "表示される数値は「だいたい」の目安として扱ってください。";
}
