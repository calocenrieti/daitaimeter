namespace DaitaiMeter.Core;

/// <summary>アプリから開く外部リンク。</summary>
public static class AppLinks
{
    /// <summary>アプリ名。</summary>
    public const string AppName = "だいたいめーたー";

    /// <summary>サポートサイト。</summary>
    public const string Support = "https://calocenrieti.com/blog/daitaimeter/";

    /// <summary>GitHub のリポジトリ。</summary>
    public const string GitHub = "https://github.com/calocenrieti/daitaimeter";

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
    public const string AppLicense = "GNU Affero General Public License v3.0";

    /// <summary>アプリ本体のライセンス本文。</summary>
    public const string AppLicenseUrl = "https://www.gnu.org/licenses/agpl-3.0.html";

    /// <summary>同梱する Ultralytics YOLO モデルのライセンス。</summary>
    public const string YoloLicenseUrl = "https://www.ultralytics.com/license";

    /// <summary>同梱する PP-OCRv6 モデルと辞書のライセンス。</summary>
    public const string PaddleOcrLicenseUrl = "https://github.com/PaddlePaddle/PaddleOCR/blob/main/LICENSE";

    /// <summary>注意書き。</summary>
    public const string Disclaimer =
        "バトルログには DOT / HOT の記録が無く、読み取りも OCR のため確実ではありません。" +
        "表示される数値は「だいたい」の目安として扱ってください。";
}
