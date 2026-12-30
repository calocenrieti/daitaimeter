# だいたいめーたーとは
だいたいめーたーは、FF14のバトルログを画面キャプチャ、OCRし、DPSを算出するWindowsアプリです。<br>
バトルログの画面キャプチャとOCRで実現しているため、次のような特徴があります。<br>
- FF14ゲームクライアントのメモリ取得やパケット取得などは行いません。
- バトルログに表示されない継続ダメージ（DOT）や継続ヒール（HOT）、床ダメージなどは、DPSとして計上されません。
- OCRのため、文字認識に不安定さがどうしてもあり、キャラクターや値などにどうしても振れが起こる可能性があります。

以上のような仕様から、DPSが**だいたい**わかるアプリということで、**だいたいめーたー**と名付けました。<br>
<br>
# アプリのダウンロード
マイクロソフトストアからダウンロードできます<br>
自動更新されるので安心です。<br>
<br>
https://apps.microsoft.com/detail/9NM4TJ9XQQTT?hl=ja-jp&gl=JP&ocid=pdpshare<br>
<br>
# 使用しているもの
- Windows.Graphics.Capture<br>
画面キャプチャに。
- Ultralytics YOLO26M<br>
文字列やアイコンなどの検出に。独自学習しONNXで利用
- PaddleOCR ppocrv6_rec<br>
OCRに。onnxで利用。
- WindowsML<br>
上記2つのonnxモデルの推論に。
- WinUI3<br>

UIはC#、キャプチャや推論はC++、テストはpythonで実施しています。<br>
コードにはUltralyticsのものはありませんが、モデルがUltralyticsのものなのでAGPL3.0としています。<br>
