using DaitaiMeter.Core;
using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.System;

namespace DaitaiMeter.Dialogs;

/// <summary>設定画面から開く説明・ライセンス・リンク。</summary>
internal static class InfoDialogs
{
    /// <summary>既定のブラウザーで URL を開く。</summary>
    /// <param name="url">開く URL。</param>
    public static async Task OpenAsync(string url)
    {
        if (Uri.TryCreate(url, UriKind.Absolute, out var uri))
        {
            await Launcher.LaunchUriAsync(uri);
        }
    }

    /// <summary>アプリの説明を出す。</summary>
    /// <param name="root">表示に使う <see cref="XamlRoot"/>。</param>
    public static async Task ShowAboutAsync(XamlRoot root)
    {
        var panel = new StackPanel { Spacing = 12, MinWidth = 380 };
        panel.Children.Add(new TextBlock
        {
            Text = $"{AppLinks.AppName} {AppVersion.Display}",
            FontSize = 20,
            FontWeight = FontWeights.SemiBold,
        });
        panel.Children.Add(Note(AppLinks.Description));
        panel.Children.Add(Note(AppLinks.Disclaimer));
        panel.Children.Add(Link("サポートサイト", AppLinks.Support));
        panel.Children.Add(Link("GitHub", AppLinks.GitHub));
        panel.Children.Add(Link("不具合報告", AppLinks.Issues));
        panel.Children.Add(Link("寄付", AppLinks.Donation));

        await ShowAsync(root, "だいたいめーたーについて", panel);
    }

    /// <summary>ライセンスを出す。</summary>
    /// <param name="root">表示に使う <see cref="XamlRoot"/>。</param>
    public static async Task ShowLicenseAsync(XamlRoot root)
    {
        var panel = new StackPanel { Spacing = 8, MinWidth = 460 };

        panel.Children.Add(Header("だいたいめーたー本体"));
        panel.Children.Add(Link(
            $"{AppLinks.AppName} {AppVersion.Display} — {AppLinks.AppLicense}",
            AppLinks.AppLicenseUrl));

        panel.Children.Add(Header("同梱しているモデルと辞書"));
        panel.Children.Add(Link(
            "best_fp16.onnx — Ultralytics YOLO26M — GNU AGPL v3.0",
            AppLinks.YoloLicenseUrl));
        panel.Children.Add(Link(
            "PP-OCRv6 の rec モデル — Apache License 2.0",
            AppLinks.PaddleOcrLicenseUrl));
        panel.Children.Add(Link(
            "ppocrv6_dict.txt — Apache License 2.0",
            AppLinks.PaddleOcrLicenseUrl));

        panel.Children.Add(Header("使用している NuGet パッケージ"));
        if (NuGetLicenseData.Packages.Length == 0)
        {
            panel.Children.Add(Note("ライセンス情報を取得できませんでした。"));
        }
        else
        {
            foreach (var (name, version, license, url) in NuGetLicenseData.Packages)
            {
                var text = $"{name} {version} — {license}";
                panel.Children.Add(url is null ? Note(text) : Link(text, url));
            }
        }

        panel.Children.Add(Header("ゲームについて"));
        panel.Children.Add(Note(
            "本アプリは株式会社スクウェア・エニックスの製品ではありません。" +
            "FINAL FANTASY XIV の利用規約に従って使用してください。"));
        panel.Children.Add(Link("FINAL FANTASY XIV 利用規約", AppLinks.Ff14Terms));

        await ShowAsync(root, "ライセンス", panel);
    }

    private static async Task ShowAsync(XamlRoot root, string title, FrameworkElement content)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            Title = title,
            Content = new ScrollViewer { Content = content, MaxHeight = 460 },
            CloseButtonText = "閉じる",
            DefaultButton = ContentDialogButton.Close,
        };

        await dialog.ShowAsync();
    }

    private static TextBlock Header(string text) => new()
    {
        Text = text,
        FontWeight = FontWeights.SemiBold,
        Margin = new Thickness(0, 8, 0, 0),
    };

    private static TextBlock Note(string text) => new()
    {
        Text = text,
        TextWrapping = TextWrapping.Wrap,
        Opacity = 0.8,
    };

    private static HyperlinkButton Link(string text, string url) => new()
    {
        Content = text,
        NavigateUri = new Uri(url),
        Padding = new Thickness(0),
    };
}
