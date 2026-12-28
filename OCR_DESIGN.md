# バトルログ OCR・集計の設計検討

この文書は、今後の実装に向けた検討内容を記録したものです。静止画像 OCR、動画を使った行追跡の実験用プログラム、キャプチャと推論の接続、DLL から C# へのログ送信、C# 側のパースと集計は実装済みです。追跡の精度は未検証であり、GUI はまだ実装していません。採用方式や数値のしきい値は、実際のログ画像を使った検証後に決定します。

実装済みの範囲、検討中の論点、仮置きの値、今後の実装順序は [PROJECT_STATUS.md](PROJECT_STATUS.md) にまとめています。仕様は [dps_ocr_spec.md](dps_ocr_spec.md)、ビルドと実行手順は [README.md](README.md) です。

## 目的と前提

- FF14 のバトルログを画面キャプチャし、OCR した文字列から、実行者・アクション・対象・ダメージ量などを抽出して集計する。
- C# GUI で DPS などの数値とグラフを、リアルタイムに近い形で表示する。
- FF14 のウィンドウモードとウィンドウ全画面モードを対象とし、排他的フルスクリーンは現時点では対象外とする。
- 推論は Windows ML を主経路として実行プロバイダーを探索し、GPU 内のゼロコピーを基本方針とする。探索順はデバイスクラス（dGPU／iGPU／NPU）ごとに固定し、DirectML を最終フォールバックとする。対応 GPU、アダプター、共有・同期と実際の転送は実機で検証する。
- 今後の検出はバトルログ用 YOLO26n、認識は PP-OCRv6 Rec を用いる。文字とアイコンは別矩形とし、文字の前後を分割してアノテーションする。既存の PP-OCRv6 det は旧実験用である。
- OCR の画像切り出しは検出矩形の上下左右に元画像上で 1 px の余白を仮に設け、画像端で制限する。静止画の少数例で 0・1・3 px を比較した暫定値であり、正解データによる精度検証は未実施。
- ユーザー提供の更新版 `best_fp16.onnx` は 11 クラス（`dps_ocr_spec.md` 末尾参照）で、提供者によると ID 9 の `timestamp` も学習済み。float32 入力 `[1,3,640,640]`、float32 出力 `[1,300,6]`。更新版と `PP-OCRv6_small_rec_fp16.onnx` の CPU 動画試験は下記参照。検出・認識の正解率や Windows ML GPU EP は未検証。
- 当面 `icon_arrow` は `⇒`、`icon_pop` と `icon_hq` はデバッグ用に `[POP]` と `[HQ]` に置換する。`icon_pop` は将来的には除去する方向。同一クラスの重複は IoU 0.8 で仮に抑制する。
- 標準 `yolo26n.onnx` は COCO クラスであり、FF14 用モデルではない。接続・入出力の検証のみに使う。
- 参考リポジトリはユーザー本人が所有し、コード流用の許可を得ている。ただし依存関係やライセンスを確認して必要な部分を選ぶ。

## 現在の実装範囲

C++ DLL に Windows.Graphics.Capture、指定矩形の GPU 切り出し、Compute Shader、C# からの開始・停止および FPS の目標上限設定がある。取得した画像は D3D11 テクスチャとしてネイティブ側に渡せる。別の x64 検証プログラムで、PNG から CPU の det・rec を実行し、矩形・文字列・信頼度を出力できる。行の分割や誤認識は残り、精度の定量評価は未実施。

Windows ML のヘッダー・NuGet 依存関係は準備済みで、GPU テクスチャから Windows ML の推論入力への接続は `src\ocr\inference.cpp` に実装した。キャプチャのテクスチャは D3D12 に共有して CPU に読み戻さず、検出・OCR の入力は DirectML の GPU 割り当てに置いたまま渡す。実行プロバイダーは `src\ocr\ep_select.h` が Windows ML のカタログから選ぶ。実測結果は「本番の推論パイプライン」の節を参照する。静止画の実行方法は [README.md](README.md) を参照する。`ocr::Recognizer` は det モデルを必要とせず rec モデル・辞書だけで領域認識を実行できるが、現在は CPU EP・CPU 画像である。

別途、EP カタログ列挙と CPU／DirectML 比較用の `src\ocr\ep_probe.vcxproj`・`src\ocr\ep_smoke.py` を追加した。実行環境では ONNX Runtime 1.28.3 の DirectML に、YOLO は426ノード、OCR は246ノードが割り当てられ、CPU にそれぞれ `Mod` 1ノード、`Slice`・`Concat` 2ノードが割り当てられた。最適化後の割当であり、全処理がGPU上という意味ではない。2枚のサンプル画像で YOLO 候補は同クラス・IoU 0.9以上で74/74、98/98が対応し、各画像から一つ選んだOCR領域のCPU／DirectML文字列は一致した。これは正解率や他の画像・機器の動作を示さない。入力・出力はCPUメモリであり、転送量・速度・使用GPUのLUIDは未検証。実行方法は [README.md](README.md) を参照する。

参考プロジェクトの動画経路は GPU 上の元フレームを保持して処理を続けるが、GPU 前処理時も YOLO 入力テンソルを CPU に読み戻し、IO Binding に CPU メモリを使う。OCR が必要な場合はフレーム全体を CPU に読み戻す。そのため同コードを流用しても推論入力のゼロコピーにはならない。そこで `src\ocr\inference.cpp` では、D3D11/D3D12 共有、LUID の一致、共有フェンスによる同期、DirectML の GPU 割り当てへの直接入出力を自前で実装し、転送量と速度を GPU ごとに測った。結果は「本番の推論パイプライン」の節に記録している。EP が非対応の場合は使用経路と理由を明示し、ゼロコピーを装わない。

確定したログ行は `src\capture\log_queue.h` の有限キュー（4096 件）に積み、`CapturePollLogs` で C# に渡す。推論との接続は `src\dll\ocr_session.cpp` の `CaptureCreateOcr` 系が担い、キャプチャの最新フレームを奪わずに参照を増やして推論へ渡す。C# 側は `src\csharp\Ff14Dps.Capture` の `CaptureClient` / `NativeLogSource` がキューを読み、`src\csharp\Ff14Dps.LogProcessing` の `BattleLogParser` が `CombatEvent` に変換し、`DpsAggregator` と `EncounterTracker` が集計する。ゲームを起動せずに検証できるよう、`CapturePushLogs` で外から同じキューに積める。

### 正解データ用のフレーム

`session-state\files\annotation_frames` に動画 `sample\wol_20261128110751294.mp4` から抽出した未加工 PNG を置いた。画像は 482×344、元動画の SHA-256 は `aa1ff3c2e63412bdcea6741357993f0055725992c6ed10c65aa227704e757c2b`。画像にはプレイヤー名等が含まれ得るため外部公開しない。

| ファイル | 元フレーム番号（0 始まり） | 元動画 PTS（秒） |
|---|---:|---:|
| `frame_01.png` | 0 | 0.050000 |
| `frame_02.png` | 300 | 5.050000 |
| `frame_03.png` | 600 | 10.050000 |
| `frame_04.png` | 1200 | 20.050000 |
| `frame_05.png` | 1800 | 30.050000 |
| `frame_06.png` | 2400 | 40.050000 |
| `frame_07.png` | 3000 | 50.050000 |
| `frame_08.png` | 3500 | 58.383333 |

追跡用に `sequence_5s\frame_01.png`〜`frame_05.png` は元フレーム 298〜302、`sequence_30s\frame_01.png`〜`frame_05.png` は 1798〜1802 の連続 5 枚。各 `frame_03.png` はそれぞれ上表の `frame_02.png`、`frame_05.png` と同一フレーム。抽出点は時間間隔で選んだ候補であり、特定のアイコンやスクロール事例を含むことは未確認。追跡やスクロール退出の正解には前後の連続フレームまたは元動画の確認が必要。

正解データはまず、各画像の文字セグメント・各アイコンの矩形と種類（元画像の左上を原点とするピクセル座標）から始める。文字列の正解は必要な一部の行だけでよい。同一物理行・セグメントの追跡用 ID、行順と折り返し、元の RawLog も、判断できる範囲で別途記録する。未確認の項目は空欄のまま区別し、推測を正解としない。

## 動画による OCR・追跡の実験

`src\ocr\video_ocr.py` は FFprobe のフレーム時刻と FFmpeg のデコード結果を照合し、選択フレームを C++ の `video_worker.exe` に渡すオフライン検証ツールです。Python 3、PATH 上の `ffmpeg`／`ffprobe`、静止画版と同じ Windows ML と OpenCV が必要です。FFmpeg の配布条件は使用するビルドに応じて確認してください。

Visual Studio 開発者 PowerShell での実行例（OpenCV の場所を環境に合わせて変更）:

```powershell
msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="D:\opencv-4.13.0_build_for_wol2\install" /p:OcrVideoBuild=true
python .\src\ocr\video_ocr.py .\sample\wol_20261128110751294.mp4 .\x64\Release\ocr_sample\baseline.jsonl --mode baseline --stride 30 --max-frames 30
python .\src\ocr\video_ocr.py .\sample\wol_20261128110751294.mp4 .\x64\Release\ocr_sample\tracked.jsonl --mode tracked --stride 30 --max-frames 30
```

`--stride 1` は全フレーム、`--stride 30` は 30 フレームごとに処理します。`--max-frames` は省略可能です。既定は `--mode tracked --stride 30` です。出力先は事前に存在しないパスを指定してください。出力フォルダー内の一時ファイルからハードリンクで公開するため、ハードリンクをサポートするファイルシステムが必要です。モデルや実行ファイルの場所、FFmpeg のパスは `--help` で確認できます。動画・出力に含まれるキャラクター名等は外部公開しないよう注意してください。

UTF-8 JSON Lines は `metadata`、各 `frame`、`summary` の順です。frame には元フレーム番号、動画先頭からの秒数 `time_seconds`、元の PTS `source_time_seconds`、処理時間、rec 実行回数、スキップ数、共通上下移動推定 `scroll_y`、失われた ID、欠落の可能性と検出結果が含まれます。`baseline` は各領域を毎回 rec し、`tracked` は暫定 ID を割り当てます。`ambiguous` は対応や文字列が不確かな可能性、`recognized` はそのフレームで rec したか、`candidates` は実際の認識候補・最大信頼度・観測回数です。候補が 16 種を超えた場合は `candidates_truncated` を立てます。出力の `text` は最新の rec 結果であり、確定や多数決を意味しません。

現在の追跡は同一行の近接矩形を結合し、画像の類似度、行順と複数候補の共通上下移動を用いる簡易方式です。新規行、画素変化が大きい行、低信頼行、一定時間経過した行を再認識します。0.25 秒を超える間隔では対応を不確かとし、再認識します。`source_frames_skipped` がある場合や追跡が失われた場合も欠落の可能性を通知します。これらの警告は欠落を証明するものではなく、警告がないことも完全性を保証しません。矩形の分割・統合、同文連続、急速スクロール、スクロールと無関係な表示物、同位置への新行、文字の誤認識には未解決のケースがあります。行 ID は集計にそのまま利用しないでください。

サンプルの先頭 30 フレームを 30 フレーム間隔で処理した参考実行では、baseline と tracked は各 510 回 rec し、同じ矩形に対する文字列は 510 件すべて一致しました。一方、tracked は延べ 379 件の ID を失っており、行追跡の精度を示すものではありません。広い間隔では rec 削減よりも再認識を優先します。全フレーム入力時の削減、見落とし・誤結合の定量評価には時刻付き正解データが必要です。

透過背景では背後の動きが det や画素類似度を変化させるため、ID の喪失・誤対応や rec 増加が起こり得ます。不透明背景を推奨候補としつつ、透過・非透過それぞれの実動画で評価します。

### 30 FPS 相当の比較と正解データ

60 FPS のサンプル動画の先頭から１フレームおきに 60 枚を選択し、30 FPS 相当の約２秒間を CPU で比較しました。参考実行では、baseline の rec は 1,022 回、tracked は 869 回、平均処理時間はそれぞれ約 396 ms／346 ms でした。tracked の ID 喪失は延べ115件、曖昧と判断された領域は延べ290件でした。喪失には画面外への退出も含まれ、誤追跡の件数ではありません。CPU の処理時間は実測環境での値であり、30 FPS のリアルタイム処理には届いていません。

この比較は OCR 同士の比較であり、正解率、見落とし、二重計上を確定できません。パーサーは `src/csharp/Ff14Dps.LogProcessing/BattleLogParser.cs` として実装済みですが、正解データが無いためその精度はまだ測れません。正解データを作成してから評価します。

1. 上のコマンド例の `--stride 30 --max-frames 30` を両モードとも `--stride 2 --max-frames 60` に変え、別々の新規 JSONL ファイルに出力します。動画の SHA-256 をメタデータに記録し、異なる動画の結果と正解を混同しないようにしています。旧出力にはハッシュがなく、評価結果の `source_identity_verified` は false です。
2. `python .\src\ocr\evaluate_video.py template <baseline.jsonl> <reference.json>` で**未確認の雛形**を作成します。既存ファイルは上書きしません。`ocr_suggestion` と矩形は確認の手掛かりであり正解ではありません。
3. 元動画の各フレームを確認し、ログ以外の候補を削除、見落としを追加して、物理行の矩形 `[left, top, right, bottom]`、正しい `text`、フレーム間で同じ物理行を示す文字列 `truth_id` を入力します。同じ文面でも別行には別 ID を付けます。折り返しは物理行ごとに記録します。行の内容と座標を確認した後に、そのフレームの `reviewed` を true にします。空のフレームも確認済みにしてください。行の出現・消失を見落とさないよう、フレーム全体と動画を併せて確認してください。
4. 例えば画像確認用には `ffmpeg -i <動画> -vf "select=not(mod(n\,2))" -fps_mode passthrough -frames:v 60 <出力フォルダー>\frame_%04d.png` で画像を出力できます。フォルダーは事前に作成します。`frame_0001.png` は元フレーム 0、`frame_0002.png` は元フレーム 2 に対応します。画像と JSON には個人名等が含まれるため、管理・公開に注意してください。
5. `python .\src\ocr\evaluate_video.py evaluate <tracked.jsonl> <reference.json> > <report.json>` で評価します。baseline も同じ正解と比較できます。全フレームの確認済みフラグ、ID・文字列・座標、画像サイズ、フレーム番号・時刻、存在する場合は動画ハッシュの一致を検証します。未確認の雛形から精度は算出しません。

評価は矩形の軸平行外接矩形の IoU（既定 0.5）で１対１に最大件数・最大 IoU 対応します。`detection` は**フレームごとの物理行観測**について一致・未検出・余分な検出、および１回以上見つかった正解 ID 数を示します。`ocr_matched_only` の完全一致率・文字誤り率（CER）・数字列一致率は対応付いた行のみが対象で、未検出行は含みません。`tracking` は隣接する評価フレームで同じ正解行の ID が変わった回数、複数の予測 ID に分裂した正解行数、複数の正解行に対応した予測 ID 数です。検出漏れで対応が途切れた場合は ID 切替に数えません。これらは実際のイベント単位の見落としや二重計上そのものではなく、IoU や矩形の分割・統合にも左右されます。正解行が存在しない区間や分母ゼロの指標は null です。

テスト例:

```powershell
msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="D:\opencv-4.13.0_build_for_wol2\install" /p:OcrTrackTestBuild=true
.\x64\Release\ocr_sample\line_tracker_tests.exe
python .\src\tests\video_ocr_test.py
python .\src\tests\evaluate_video_test.py
```

Python テストの前に上記の `OcrVideoBuild=true` をビルドしてください。テストは同文の２行、静止・移動・消失、再認識、動画時刻とエラーを確認しますが、実動画全体の正解に対する評価ではありません。

## モデル非依存の行構築テスト

`src\ocr\offline_rows.h` と `src\ocr\offline_rows.cpp` は、呼び出し側が与える仮のセグメント追跡 ID・矩形・OCR 結果から行と RawLog を構築する実験用コアです。ID が不安定な場合の正確な重複防止は保証できません。上端で消えた場合も、スクロールを推定した不確実な結果として通知します。既定の文字セグメント連結には空白を挿入せず、必要な区切りは入力または設定で指定します。

`src\ocr\track_state.h` と `src\ocr\track_state.cpp` は、トラッキング ID 単位の状態（最高信頼度の文字、暫定／確定、再 OCR 可否、失効）を保持します。`offline_rows` は行 ID・行信頼度・結合親行 ID・送信 ID を管理し、上端退出・1 秒アイドル・終端で送信します。上端以外で消えた行は送信せず暫定のまま残し、終端時に暫定送信します。

`src\ocr\model_ids.h` はモデルの 11 クラスと `ItemKind` を 1:1 で対応させ、置換文字とテキスト判定を提供します。`ItemKind` の数値はモデルのクラス ID と一致するため、変換は `model_ids.h` を経由し、生の `static_cast` は使いません。

`src\ocr\detection_tracker.h` / `.cpp` は検出にトラッキング ID を付与します。行の間隔が 1 行しかないため、水平方向の重なりと幅の比を厳しく見て、下の行を上の行と取り違えないようにしています。スクロール量は同じクラス・同じ水平範囲の検出の `dy` の最頻値から推定します。OCR 文字のハッシュを署名として持ちますが、これは**優先度**であって拒否条件ではありません。OCR は 1 文字誤るだけで変わるため、署名の不一致で対応付けを拒むと ID が毎フレーム入れ替わります。

`src\ocr\log_pipeline.h` / `.cpp` は検出 → トラッカー → `track_state` → `offline_rows` を接続します。`line_height` と `base_x` は最初の数フレームの文字セグメントから中央値・最小値で導出し、導出できるまでのフレームは捨てずに保持して、準備できた時点でまとめて流します。

`src\ocr\log_worker.cpp` と `src\ocr\log_replay.py` は、キャプチャツールが出力した検出結果の JSONL を `log_pipeline` に流し込むオフライン再生です。推論は行いません。`src\ocr\evaluate_sends.py` は送信単位で正解と比較し、件数・完全一致率・文字誤り率・行数一致率・タイムスタンプ一致率・`uncertain` の一致率を出します。

0.95 の確定閾値、0.85 の再 OCR 間隔、1.5 行の上端退出ゾーン、0.5 の行 ID 一致率は検証用の仮値です。検出欠損、中段での消失、動画終端や曖昧な折り返しは不確実性の情報を付けます。テストの実行例:

```powershell
msbuild .\src\tests\offline_rows_tests.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\offline_rows_tests\offline_rows_tests.exe
msbuild .\src\tests\track_state_tests.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\track_state_tests\track_state_tests.exe
```

`model_ids`・`detection_tracker`・`log_pipeline` のテストと `log_worker` は `src\ocr\ocr_sample.vcxproj` のビルドスイッチで作ります。`OpenCvDir` の指定が必要です。

```powershell
$msbuild = "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
$ocv = "D:\opencv-4.13.0_build_for_wol2\install"
foreach ($m in "OcrModelIdsTestBuild","OcrDetectionTrackerTestBuild","OcrLogPipelineTestBuild","OcrLogWorkerBuild") {
    & $msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir=$ocv "/p:$m=true"
}
.\x64\Release\ocr_sample\model_ids_tests.exe
.\x64\Release\ocr_sample\detection_tracker_tests.exe
.\x64\Release\ocr_sample\log_pipeline_tests.exe
```

実キャプチャでの再生と採点:

```powershell
python .\src\ocr\log_replay.py --input <capture.jsonl> --output replay.jsonl
python .\src\ocr\evaluate_sends.py template --replay replay.jsonl --output truth.jsonl
# truth.jsonl を人手で直し、verified を true にしてから採点する
python .\src\ocr\evaluate_sends.py evaluate --replay replay.jsonl --truth truth.jsonl
```

### 実キャプチャでの実測

60 fps・120 フレーム（`video_yolo_60fps_2s_v2.jsonl`）での結果です。送信 51 件、1 送信あたりの行数は 1 行 26・2 行 14・3 行 5・4 行 4・5 行 1・11 行 1。トラッキング ID の入れ替わりは 5.7%、`duplicate_provisional_id` 6 件、`row_id_changed` 25 件、`indent_unknown` 11 件、`ambiguous_wrap` 9 件。

幾何の条件を厳しくする前は、入れ替わり 9.3%、`duplicate_provisional_id` 26 件、`row_id_changed` 39 件でした。行の間隔が 1 行しかないため、水平方向の重なり率 0.3 では下の行が上の行の対応先として通ってしまいます。0.8 に上げ、幅の比 0.35 を追加し、スクロールの探索窓を 1.5 行から 4 行に広げたことで改善しました。

既知の制限:

- 連続する `⇒` 行は、別のログの先頭でも折り返しと見なして連結します。1 つの行動が複数対象に当たった場合の `⇒` 行と、独立した `⇒` 行は、矩形からは区別できません。`ambiguous_wrap` と `uncertain` を付けて下流に知らせます。
- 行頭のテキストが検出から漏れると、その行が新しいログか折り返しかを判定できません。`indent_unknown` を付けて単独行として扱います。1 つのログを 2 つに割る誤りは後段で復元できますが、2 つのログを連結する誤りは復元できないためです。
- 5 fps 相当の早送りでは 1 フレームのスクロールが 3〜16 行に達し、追跡が成立しません。実運用の 30〜45 fps を前提とします。

## 本番の推論パイプライン（`src/ocr/inference`）

`src\ocr\inference.h` / `.cpp` は、キャプチャの D3D11 テクスチャ 1 枚を入力に、検出 → OCR → 行構築までを 1 フレーム単位で実行します。OpenCV には依存しません。前処理（レターボックス、切り出し、正規化）はコンピュートシェーダで行い、CTC の復号に必要な文字辞書だけを読みます。`ocr_core.cpp` の `DecodeCtc` と `LoadDictionary` は同じ処理を OpenCV 前提で持っているため、DLL には取り込まず、必要な部分だけを `inference.cpp` に持たせています（復号は argmax モデルの出力を読む `DecodeCtcBest` だけ）。

### 実行プロバイダーの選択（`src/ocr/ep_select.h`）

Windows ML のカタログを主経路とし、DXGI アダプターのデバイスクラスごとに固定の探索順で最初に成立した EP を採用します。

| デバイスクラス | 探索順 |
|---|---|
| dGPU | `NvTensorRTRTXExecutionProvider` → `AMDGPUExecutionProvider` → `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| iGPU | `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| NPU | `OpenVINOExecutionProvider` → `VitisAIExecutionProvider` → `DmlExecutionProvider` |
| CPU | `CPUExecutionProvider` |

DirectML だけが前処理済みテンソルを GPU に置いたまま受け取れるため、キャプチャと同じアダプターの DirectML をゼロコピー経路として優先します。他の EP は前処理済みテンソルを CPU に読み戻してから渡す経路になります。ただし TensorRT-RTX は、後述する条件を満たせば読み戻しの不利を補って余りある速度が出るため、探索順の先頭に置いています。

採否は「2 つのセッションを作り、実際にノードがその EP に割り当てられたか」で決めます。セッションが作れても全ノードが CPU に落ちる場合があるため、割り当てを確認しないと EP を選んだ意味がありません。却下した候補と理由は必ず記録し、`src/tests/inference_check.cpp` が表示します。

カタログ EP の扱いは 2 段階です。導入済みで未登録のものは既定で登録し（`Config::ep_prepare`）、未導入のものは既定では取得しません（`Config::ep_download`）。初回取得が数百 MB になるためです。

実測機（RTX 4070 Ti SUPER + Intel Graphics）での結果:

| 候補 | 結果 |
|---|---|
| dGPU `NvTensorRTRTXExecutionProvider` | **採用**（122.0 FPS）。検出 427 / 認識 248 ノードがすべて TensorRT に載る |
| dGPU `AMDGPUExecutionProvider` | 却下。カタログに無い |
| dGPU `OpenVINOExecutionProvider` | 却下。`no matching device` |
| dGPU `DmlExecutionProvider` | 次点（73.0 FPS）。TensorRT-RTX が使えない環境では採用される |
| iGPU `OpenVINOExecutionProvider` | **採用**（4.6 FPS）。検出 427 / 認識 250 ノードがすべて OpenVINO に載る |
| iGPU `DmlExecutionProvider` | 次点（5.7 FPS）。OpenVINO が使えない環境では採用される |

探索順はデバイスクラス単位なので、dGPU と iGPU の両方がある機体ではキャプチャが iGPU でも dGPU の系統が先に試されます。`Config::ep_adapter_only`（`src/tests/inference_check.cpp` の `--adapter` 指定時に自動で有効）を立てると、指定アダプタの候補だけに絞って単体で測れます。

Intel 内蔵 GPU では探索順どおり OpenVINO が採用されますが、実測では DirectML の方が 1.2 倍速い（216.65 ms 対 175.33 ms）結果でした。OpenVINO はゼロコピー不可で前処理済みテンソルを読み戻すため、その分が上乗せされています。探索順は仕様どおり OpenVINO 先頭のままにしていますが、内蔵 GPU の実用性を優先するなら DirectML を先頭にする判断余地があります。

`OpenVINOExecutionProvider` を明示指定すると NVIDIA 上でも動きますが、231.82 ms（4.3 FPS）でした。文字列は DirectML と完全に一致し、信頼度だけが 0.01〜0.02 ずれます。

処理の流れ:

1. `ID3D11Texture2D` を共有ハンドル経由で D3D12 のテクスチャに開き、CPU に読み戻さない。
2. 検出の前処理（640×640 レターボックス）をコンピュートシェーダで書き、DirectML の GPU 割り当てとして `best_fp16.onnx` に渡す。出力 300×6 の float（7 KB）だけを CPU に読み戻す。
3. 検出結果を `log::Detection` に変換し、`log_pipeline` に渡してトラッキング ID と行を得る。
4. 文字セグメントの矩形を 48×320 に切り出して 1 つのバッチに詰め、`PP-OCRv6_small_rec_argmax_fp16.onnx` に 1 回で渡す。このモデルは末尾に `ArgMax` / `ReduceMax` を畳み込んであり、全 EP で共通に使う。TensorRT-RTX ではさらにバッチを固定する。
5. 認識の出力は `[N, steps]` の 2 テンソル（クラス番号と確率）だけで、バッチ 17 でも 1.1 KB しかない。DirectML をキャプチャと同じアダプターで使うゼロコピーの場合は入力テンソルだけを GPU に残し、この 1.1 KB を読み戻す。
6. 復号した文字を `log_pipeline` に戻し、行と送信を得る。

性能を決めた要因は 4 つで、いずれも実測で切り分けました。

**1. OCR の入力幅を 1 種類に固定する。** DirectML は直近の入力形状しか保持せず、形状が変わるたびにグラフを再計画します。実測では 1 形状あたり約 80 ms、キャッシュに当たれば約 1.5 ms でした。切り出しごとに幅が変わると毎フレーム十数回の再計画が起きます。幅を 64 の倍数に丸めて 11 種類に絞ったところ、かえって悪化しました（895 ms）。11 形状を巡回すると 11 × 80 + 23 × 1.5 ≈ 915 ms になるという見積もりと一致します。幅を 320 に固定しただけで 780 ms → 128 ms になりました。320 は PP-OCR の学習時幅なので、長い行を縮めることは精度の面でも妥当です。

**2. 切り出しを 1 回のバッチにまとめる。** 認識モデルのバッチ次元は動的なので、1 フレームの全切り出し（実測で 34 個）を 1 回で流せます。128 ms → 96 ms。

**3. CTC の argmax をモデルに畳み込む。** 認識の出力は 1 切り出しあたり 40×18710 の float で 3 MB、34 個で 101 MB あります。出力を GPU のままにして何も読み戻さない実験では 1 フレームが 3.16 ms になったため、残る 96 ms は読み戻しそのものであると確定しました。当初は DirectML のゼロコピー経路だけコンピュートシェーダで最良クラスを求めていましたが、2026-12-24 に `src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した派生モデル 1 本に統一しました。出力は `[N, steps]` の 2 テンソル（バッチ 17 で 1.1 KB）になり、96 ms → 11 ms（DirectML）、51.36 ms → 4.46 ms（TensorRT-RTX）。

**4. TensorRT-RTX を使うための条件を満たす。** 次の 2 つの条件が必要でした。

*条件 1: 入力形状は完全に固定でなければならない。* TensorRT-RTX は最適化プロファイルの min/opt/max 範囲を受け付けず、1 つの静的形状に対してのみエンジンを構築します。範囲を渡すとエンジン構築自体は成功し（248 ノード）、実行時に `Static dimension mismatch ... Expected dimensions are [32,3,48,320]` で落ちます。そこで `Config::ocr_batch` を導入し、TensorRT-RTX が選ばれたときだけ `x:<N>x3x48x320` の静的形状を宣言します。切り出し数が N に満たない場合は `OcrPreprocessor::Blank()`（`resized_width = 0` でシェーダがゼロを書く）で埋め、N を超える場合は N 個ずつのチャンクに分けて余りを次チャンクで処理します。DirectML は動的バッチのままの方が速い（固定 32 にすると OCR が 10.5 ms → 20.1 ms）ため、この固定は TensorRT-RTX のときだけ適用します。

バッチ数は TensorRT のカーネル選択に依存し、1 切り出しあたりのコストはバッチ数に対して単調ではありません。62 切り出しのフレームでの実測は次のとおりです。

| バッチ | 12 | 15 | 16 | **17** | 18 | 20 | 24 | 32 |
|---|---|---|---|---|---|---|---|---|
| OCR 平均 | 5.07 ms | 6.40 ms | 6.23 ms | **4.44 ms** | 4.66 ms | 4.94 ms | 5.72 ms | 8.09 ms |

既定値は実測最良の 17（`kTensorRtOcrBatch`）で、`--ocr-batch` / `Config::ocr_batch` で上書きできます。

*条件 2: ロジットを CPU に読み戻さない。* 認識の出力は `[N, steps, 18710]` の float で、バッチ 32 では 95.8 MB あります。実測の実効帯域 2.5 GB/s では読み戻しだけで 43 ms かかっていました（これが TensorRT-RTX が 51 ms だった原因です）。そこで `src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した `model/PP-OCRv6_small_rec_argmax_fp16.onnx` を用意しました。出力は `[N, steps]` の 2 テンソル（バッチ 17 で 1.1 KB）になり、OCR は 51.36 ms → 4.46 ms になりました。2026-12-24 にこの派生モデルを全 EP の既定にしたため、条件 2 は「満たすかどうか」ではなく「常に満たされている」状態です。DirectML でも argmax モデルの出力は logits モデルの `argmax(axis=2)` と完全に一致することを確認しています（バッチ 1 / 4 / 17 で index・value とも完全一致）。

実測値（`sample\image.png` 482×345、60〜120 フレーム、ウォームアップ 10〜20）:

| 項目 | RTX 4070 Ti SUPER（TensorRT-RTX） | RTX 4070 Ti SUPER（DirectML） | Intel Graphics（OpenVINO） | Intel Graphics（DirectML） |
|---|---:|---:|---:|---:|
| 合計（平均） | **8.20 ms（122.0 FPS）** | 13.70 ms（73.0 FPS） | 216.65 ms（4.6 FPS） | 175.33 ms（5.7 FPS） |
| ブリッジ | 0.09 ms | 0.09 ms | 0.21 ms | 0.19 ms |
| 前処理 | 0.26 ms | 0.26 ms | 0.57 ms | 0.98 ms |
| 検出 | 3.17 ms | 2.84 ms | 47.15 ms | 41.33 ms |
| OCR | 4.44 ms | 10.42 ms | 168.62 ms | 133.38 ms |
| 行構築 | 0.10 ms | 0.10 ms | 0.11 ms | 0.11 ms |

実行間のばらつきは数 % 程度です（同じ条件の別実行で DirectML は 13.66〜14.60 ms / 68.5〜73.2 FPS、TensorRT-RTX は 8.16〜8.99 ms / 111〜122 FPS、Intel は 175.33〜176.46 ms / 5.7 FPS）。

2026-12-24 に認識モデルを argmax 派生モデル 1 本に統一した後の再測（20 フレーム、ウォームアップ 5）では、RTX 4070 Ti SUPER で TensorRT-RTX 8.59 ms（116.4 FPS、OCR 4.72 ms）、DirectML 11.75 ms（85.1 FPS、OCR 8.29 ms）でした。DirectML のゼロコピー経路は入力テンソルだけを GPU に残し、argmax 出力 1.1 KB を読み戻します。

CPU 実行（`--cpu`）は 616.41 ms（1.6 FPS）でした。検出 180.90 ms、OCR 427.28 ms で、GPU 実行との差はほぼ推論そのものです。

argmax モデルの出力が正しいことは 2 通りで確認しました。1 つは同じ入力で CPU 経路（`--cpu-ocr`）と文字列を突き合わせる方法で、62 個の項目の文字列は完全に一致し、信頼度だけが 4 件で 0.01〜0.02 ずれました。CPU 経路は 1 切り出しずつ、GPU 経路は 34 個まとめて流すため、DirectML が選ぶカーネルと精度が変わることによる差です。もう 1 つは DirectML 上で logits モデルと argmax モデルに同じ入力を与える方法で、バッチ 1 / 4 / 17 のいずれでも `argmax(axis=2)` と完全に一致しました。

DirectML と TensorRT-RTX の間では 62 行中 10 行が異なりますが、内訳は信頼度の 0.01〜0.02 の差と 1 文字（`ドシスIII` / `ドシスII`）で、fp16 カーネルの丸め方の違いによるものです。同じ EP を 2 回実行した場合は 62 行すべて一致するため、追跡・結合の状態機械は決定的です。

既知の制限:

- Intel の内蔵 GPU では OpenVINO で 4.6 FPS、DirectML で 5.7 FPS と、どちらも 30 FPS に届きません。検出と OCR の両方が GPU 性能に比例して遅くなります。
- Intel 内蔵 GPU の探索順は仕様どおり OpenVINO 先頭ですが、実測では DirectML の方が速い。順序の見直しは未判断。
- AMD の GPU では未実測です。`AMDGPUExecutionProvider` はカタログに無いため、AMD 機では DirectML が使われます。
- TensorRT-RTX のバッチ既定値 17 は 1 つのシーン（62 切り出し）での実測値です。切り出し数が大きく変わるシーンでは `--ocr-batch` で再調整する余地があります。
- 毎フレーム全切り出しを OCR します。`track_state` の再 OCR 間隔（5 フレーム）を使う間引きは未適用です。NVIDIA では 120 FPS 前後あるため現状は不要ですが、内蔵 GPU では必要になります。
- 検出の出力は CPU に読み戻します。7 KB なので削る必要がないと判断しました。

実行方法:

```powershell
$msbuild = "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
& $msbuild .\src\tests\inference_check.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\inference_check\inference_check.exe --model-dir .\model --frames 120 --warmup 10
```

EP の探索結果を見るには `--ep auto`（既定）のまま実行します。特定の EP を強制するには `--ep <EP 名>`、カタログ EP の登録を止めるには `--no-ep-prepare`、未導入の EP の取得を許可するには `--ep-download` を付けます。

## YOLO / RF-DETR 検出器の OCR オフライン試験

`session-state\files\sample_yolo_ocr.py`（静止画）と `video_yolo_trial.py`（動画）は、同じ PP-OCRv6 Rec・行構築処理に YOLO または RF-DETR ONNX を接続する CPU 試験であり、DLL や上記 C++ 行構築コアには接続されていない。動画はバトルログ領域に切り出し済みであることを前提とし、全画面からログ領域を検出・切り出す機能はない。Python の OpenCV・NumPy・Pillow・ONNX Runtime を使う。RF-DETR の `dets` / `labels` 出力をクラス確率と元画像座標へ変換する。前処理は学習時に合わせた 512 固定入力・縦横比維持・拡大なし・右下ゼロ埋め・ImageNet 正規化を行う。モデルは `model\rfdetr.onnx` に置くか `--detector` で指定する。YOLO 既定値は従来どおり `model\best_fp16.onnx`。検出信頼度 0.25、同一クラス IoU 0.8 の重複抑制、OCR 余白 1 px は試験用の仮値である。

RF-DETR Small 512 の学習済みモデルを `D:\X-AnyLabeling\rfdetr.onnx` にエクスポートした場合の静止画試験例:

```powershell
python .\session-state\files\sample_yolo_ocr.py --detector-type rfdetr --detector D:\X-AnyLabeling\rfdetr.onnx --dedup --threshold 0.25 --margin 1 --ocr-threshold 0.70 --icon-threshold 0.80 frame_01.png frame_02.png
```

動画でも同じ検出器を指定でき、YOLO と同じ PP-OCRv6・追跡候補処理を比較できる:

```powershell
python .\session-state\files\video_yolo_trial.py .\sample\wol_20261128110751294.mp4 .\session-state\files\trial_rfdetr.jsonl --stride 12 --detector-type rfdetr --detector D:\X-AnyLabeling\rfdetr.onnx
python .\session-state\files\video_yolo_report.py .\session-state\files\trial_rfdetr.jsonl .\session-state\files\trial_rfdetr.txt
```

モデルの学習クラス順は `dps_yolo.py` と同じ 11 クラスである必要がある。各検出と OCR は処理対象フレームごとに実行し、行 ID は ByteTrack の ID ではない。既存どおり CPUExecutionProvider で実行する。動画試験の OCR モデルは既定では `PP-OCRv6_small_rec.onnx` で、`--recognizer .\model\PP-OCRv6_small_rec_fp16.onnx` により変更できる。モデルの学習状態は自動判別できないため、メタデータには未確認として記録する（`best_fp16.onnx` は学習済み）。

出力先には存在しないファイルを指定する。60 FPS 動画の `--stride 12` は約 5 FPS の間引きであり、間の短い表示や動きを見落とし得る。`--stride 1` は全フレーム。JSONL は入力時刻と検出矩形、OCR 文字列、暫定レコード、確定理由・警告を含む。スクロール退出は推定であり、中段消失や動画終端も不確実な試験結果である。追跡の誤対応、同文の連続、重複、折り返しや OCR の正確さは未検証で、集計の入力に使わない。画像と出力には名前などが含まれるため外部公開しない。Windows ML の GPU EP やゼロコピーの検証ではない。

### タイムスタンプ付き動画の試験

提供動画 `wol_20261220081049360.mp4`（484×418、60 FPS、約602秒）を、更新版 `best_fp16.onnx` と `PP-OCRv6_small_rec_fp16.onnx` で CPU 推論した。10秒間隔で60フレーム、および先頭110フレームを元動画の6フレーム間隔（約10 FPS、約10.9秒）で試験した。後者では110フレームすべてで timestamp クラスの検出があったが、検出数は正解数を意味しない。timestamp は文字認識せず `[TIMESTAMP?]` として出力する。OCR モデルは内部 FP16 でも外部入出力は float32 だった。

従来は10秒地点で `[PHYS]` の直後に次行の数値が続く候補が2組とも未結合だった。当初は行末アイコンが右端から文字高の4倍以内で、次行との中心間隔が文字高の2倍以内の場合に仮結合する条件を追加した。その後、下記のタイムスタンプなし動画の検証を踏まえて条件を変更した。フレーム単位と追跡の両方で共通ルールを用い、結合理由を記録する。

同一条件で再試験したところ、10秒地点の上記2組は結合候補になった。先頭110フレームでは検出・OCRの各行は前回と全て一致し、物理行間の結合は205から297へ増加、解除は0だった。10秒間隔60フレームでは99から139へ増加、解除は0だった。これはフレームごとの観測数であり、同じ行を複数回含む。正解データによる精度・誤結合率や旧モデルからの精度向上は未評価である。

旧結果は `session-state\files\timestamp_new_models_trial.jsonl` と `timestamp_new_models_10fps_11s.jsonl`、新結果は `timestamp_icon_wrap_10sec_60.jsonl` と `timestamp_icon_wrap_10fps_11s.jsonl` にある。`session-state\files\timestamp_icon_wrap_review\index.html` は新結果の6フレームを画像と仮結合テキストで表示し、新条件による結合を明示する。いずれも名前等を含むため公開しない。10 FPS 相当の再実行例（出力先は新規パス）:

```powershell
python .\session-state\files\video_yolo_trial.py <動画パス> <新しい出力.jsonl> --stride 6 --max-frames 110 --detector .\model\best_fp16.onnx --recognizer .\model\PP-OCRv6_small_rec_fp16.onnx
```

### タイムスタンプなし動画の試験

提供動画 `wol_20261213171310028.mp4`（482×346、60 FPS、232秒）を同じモデルで CPU 試験した。冒頭110フレームを6フレーム間隔、全動画を10秒間隔で24フレーム抽出した。10秒間隔の試験では、80〜120秒で `[PHYS]` の次行にダメージ数値が続く同じ表示を5回観測した。行末位置が右端から約81 px 手前だったため当初の4文字高以内の条件では結合されなかった。

現在は行末が `icon_hq` を除くアイコンで、次の検出行との中心間隔が文字高の2倍以内なら、右端までの距離やインデントによらず仮結合する。タイムスタンプの有無は問わない。次行が矢印または timestamp で始まる場合、および前行が `icon_hq` で終わる場合は結合しない。通常の文字行は、前行の右端が画像幅の右10%以内で、次行が基準左端より4 pxを超えてインデントし、前行が文末記号で終わらない場合に仮結合する。10%は検証用の仮値である。検出漏れや誤検出、アイコンで終わる別ログにより誤結合する可能性があり、候補は不確実として扱う。

行末アイコン条件では上記の表示を5フレームとも結合候補とした（独立した5件ではない）。冒頭110フレームには行末アイコン条件の結合はなかった。timestamp クラスの検出は冒頭110フレームで0、10秒間隔の24フレームで1件であり、なし動画に対する誤検出の可能性がある。さらに右端10%の条件で10秒地点の「30567ダ」と「メージ。」が結合された。24フレームの行間結合は24から29に増え、前回結合したものの解除はなかった。正解データによる精度・誤結合率は未評価。`session-state\files\no_timestamp_percent_review\index.html` で0、10、40、80、120、180秒の画像・仮結合結果を確認できる。名前等を含むため外部公開しない。

初回の簡易追跡では、動画全体を 5 FPS で処理すると約59秒に 3,167 件、先頭約10秒を 30 FPS で処理すると 1,268 件の試験的な確定候補が発生した。いずれも同一画面上の行を別 ID として再出力した疑いが多数あり、実際のログ件数・精度を表さない。文字列が同じでも別の実イベントの可能性があるため、単純な文字列一致で削除してはならない。`lost_timeout` と EOF は確実な画面外退出の証明ではなく、検証用の不確実な出力である。折り返しが結合できた例もあるが、それだけで結果の正しさは保証できない。

先頭約2秒のフレームで、同じ文字列が前後それぞれに一度ずつ現れる行を3行以上使い、フレーム間の垂直移動量の中央値を参考測定した。30 FPS の隣接59組中58組で測定でき、中央値は約 -95〜0 px だった。元の 60 FPS の隣接フレームでも同程度の跳びが観測された。文字列一致による推定であり正解値ではないが、高速な画面移動や追跡の断絶を検証する必要がある。

代替試行として、3 行以上の一意な文字列に基づく共通移動量と行順を追跡の対応付けに追加した。確定候補は同じ 5 FPS の全動画で 2,154 件、30 FPS の先頭10秒で 800 件になったが、初回に確定された物理行の文面のうちそれぞれ 17 種類・12 種類が代替試行の確定結果には現れなかった。OCR 表記の変化や別イベントの誤統合を含み得るため、件数の減少は正確性の証明にならない。対応に共通移動量を利用した記録は警告を付け、各フレームの検出・OCR 結果は JSONL に保持する。代替試行も集計には使用しない。

## 検討中の全体構成

```text
C++ DLL
  キャプチャ → GPU 前処理 → YOLO26n 検出
			 → text_segment 追跡 → PP-OCRv6 Rec
			 → 行構築・追跡 → 差分・折り返し → RawLog
	  ↓ 確定 RawLog
C# ログ処理ライブラリ
  パース → 構造化された戦闘イベント → 集計
	  ↓ 集計スナップショット
C# GUI
  数値・グラフ・警告の表示
```

キャプチャ、画像処理、行追跡および OCR は C++ DLL に置く。パーサーと集計器は GUI から独立した C# ライブラリに置き、ルールをテスト・変更しやすくする（2026-12-23 決定。理由は「C++ DLL と C# の境界」を参照）。画像そのものではなく、OCR の文字列とメタデータを C# に渡す。OCR の結果取得に伴う GPU・CPU 間転送は、DirectML で実測済み（「本番の推論パイプライン」を参照）。他の実行プロバイダーでは別途検証する。

## OCR と行追跡

### 行の検出と対応付け

- YOLO で検出した `text_segment` を個別に追跡・OCR し、アイコンや timestamp と同じ行に配置する。旧 det 実験の近接矩形結合をそのまま使うとアイコンを再び OCR 領域に含み得る。
- 各セグメントと物理行にセッション内の一時的な ID を付け、新規・追跡中・画面外などの状態を管理する。既に OCR 済みの安定セグメントは毎フレーム OCR_rec しない。
- ByteTrack の利用を検討する。参考リポジトリの実装も候補とするが、ログ行は整列し、似た矩形が同時にスクロールするため、物体追跡の結果をそのまま正解とみなさない。
- 比較対象として、上下の行順・共通スクロール量・文字列候補を使うログ専用の対応付け方式を検証する。矩形の位置だけでは、同じ位置に現れた別行を誤結合する恐れがある。
- 高速スクロールで複数行がフレーム間に消える場合や、同一文面が実際に連続する場合を扱う。文字列一致のみを根拠に重複除外しない。確信できない場合は不明・欠落の可能性として記録する。

### 再 OCR と候補の採用

新規行を OCR し、必要に応じて時間を空けて再 OCR する。複数回の結果について、一致回数、モデルが返す信頼度、ログ構文との整合性を使って候補を評価する。採用する文字列は原則として実際に OCR が返した候補から選び、構文に合わせて数字を勝手に書き換えない。

連続フレームは同じ誤認識を繰り返す場合があり、OCR 信頼度も正解確率とは限らない。多数決で正確さは保証されないため、判定が難しい行は低信頼として候補や根拠を保持する。再 OCR の間隔・回数・しきい値は、実データで精度と負荷を測って決める。

### 暫定と確定

RawLog は原則スクロールして見えなくなったとき、または長時間滞留したときに出力する。長時間のしきい値は未確定。単なる検出漏れを画面外への退出と誤認しないこと、追跡 ID の再利用、分裂・統合・誤結合、長時間滞留後の重複抑止、停止・動画終端の取り扱いは検証が必要。暫定結果の通知・差し替えは現時点で確定仕様ではない。

2026-12-22 の決定では、暫定のままの送信を許容し、送信結果に状態と信頼度を付ける。上端以外で行が消えた場合は送信せず暫定のままとする。詳細は `dps_ocr_spec.md` の「トラッキング・行・送信の状態モデル（2026-12-22）」を参照する。

この状態モデルはモデル非依存の状態機械として実装済み。`src/ocr/track_state.h` がトラッキング ID 単位の最高信頼度・暫定／確定・再 OCR 可否を、`src/ocr/offline_rows.h` が行 ID・行信頼度・結合親行 ID・送信 ID と上端退出／1 秒アイドル／終端の送信判定を担う。YOLO・ONNX の本番統合は `src/ocr/inference.cpp` に、DLL → C# の送信 API は `CapturePollLogs`（`src/capture/capture_api.h`）に実装済み。

## C++ DLL と C# の境界（2026-12-23 決定）

### 結論

パーサーは C# 側に置く。DLL は「画素 → 確定した 1 ログ行のテキスト」までを担い、境界を越えるのは `RawLogRecord` だけとする。`src/ocr/offline_rows.h` の `RawLogRecord` がそのまま境界の型になる。パーサーを DLL に置く案も検討したが、下表のとおりデータ量が問題にならないため、変更の速さと ABI の安定を優先する。

### 境界を越えるデータ量

| 項目 | 量 |
|---|---|
| 越える単位 | 確定した 1 ログ行につき 1 件（`RawLogRecord`） |
| 送信契機 | 上端退出 / 1 秒アイドル / 終端のみ |
| 1 件の大きさ | 約 300 バイト（テキスト 60〜120 バイト + メタデータ） |
| 発生頻度 | 通常 1〜5 行/秒。24 人レイドのバーストでも 10〜20 行/秒 |
| 実効帯域 | 最大でも 10 KB/秒程度 |

毎フレームの検出結果と OCR テキストは境界を越えず、DLL 内で完結する。既存の `CaptureAcquireFrame` は 30〜45 FPS でテクスチャを返しており、ログ送信はそれより 2〜3 桁少ない。したがって「DLL と C# の送受信が多いこと」は設計上の制約にならない。

### パーサーを C# に置く理由

1. 反復速度。パーサーは実データを見て正規表現を直す作業の連続になる。C# なら GUI 側だけのリビルドで済むが、DLL に置くと推論・GPU コードを含む全体のリビルドと配置が必要になる。
2. ABI の安定。パーサーを DLL に置くと、クリティカル／ダイレクトヒット／バフ／継続ダメージ／ペットと項目が増えるたびに C の構造体が変わり、C# 側の P/Invoke 定義とバージョンがずれる。C# パーサーなら境界は `RawLogRecord` のまま固定でき、DLL と GUI を独立に更新できる。
3. 正規表現。C# は `[GeneratedRegex]` でコンパイル済みの照合器を生成でき、名前付きグループと `ReadOnlySpan<char>` も使える。C++ の `std::regex` は遅く UTF-8 の扱いも面倒で、RE2 や PCRE2 を足すと依存が増える。
4. 回帰テスト。`src/ocr/evaluate_sends.py` が出力する JSONL を C# の単体テストに食わせれば、ゲームを起動せずに数百行を 1 秒で検証できる。
5. 責務の分離。DLL はキャプチャ・GPU 前処理・YOLO・OCR・追跡・行構築だけで既に重い。ここに日本語の文法、パーティ判定、集計まで載せるとモノリスになる。

### DLL 側に残す処理

テキストだけでは復元できないものは DLL に残す。以下は実装済み。

- 折り返し結合（`src/ocr/offline_rows.h`）。インデントと右端到達の判定に bbox が要る。
- `damage_type`。物理／魔法／特殊のどのアイコンが付いたかで決まり、`RawLogRecord::damage_type` に入る。
- `has_timestamp`。timestamp クラスの検出結果。
- アイコンの位置と種類。`src/ocr/model_ids.h` が `[PHYS]` `[MAG]` `[SPEC]` `@` `[BUFF]` `[DEBUFF]` `[POP]` `⇒` `[HQ]` のトークンとしてテキストに埋め込むため、C# 側は文字列だけで位置も種類も復元できる。`at_positions` のような別フィールドは要らない。

逆に、正規表現・数値の正規化・パーティ判定・ペットの所有者統合・DPS 集計はテキストだけで決まるので C# が適所になる。

### 境界 API の形

`CaptureEnumerateWindows` と同じ 2 パス方式（`capacity` 0 で必要数を返す）のバッチ取得にする。文字単位・行単位のコールバックは行わない。

当初は `const char*` を DLL が所有する案だったが、実装では**固定長の構造体を値でコピーする**形にした。ポインタの寿命とスレッドの取り決めが不要になり、C# 側は `NativeLogRecord`（1488 バイト）を 1 回 `stackalloc` してそのまま読める。1 行 1024 バイトを超える場合は DLL 側で切り詰め、切り詰める前のバイト長を `text_length` に入れる。

```c
struct CaptureLogRecord {
    uint64_t send_id;
    uint64_t frame_id;
    uint64_t capture_time_ms;
    uint64_t first_seen_ms;
    char     text[CAPTURE_LOG_TEXT_CAPACITY];        // 1024、UTF-8、NUL 終端
    uint32_t text_length;                            // 切り詰める前のバイト長
    uint32_t has_timestamp;
    int32_t  damage_type;                            // -1 不明 / 0 無し / 1 PHYS / 2 MAG / 3 SPEC
    int32_t  reason;                                 // 0 上端退出 / 1 アイドル / 2 終端
    uint32_t uncertain;
    uint32_t note_count;
    char     notes[CAPTURE_LOG_NOTE_COUNT][CAPTURE_LOG_NOTE_CAPACITY];  // 4 x 64
    uint32_t row_id_count;
    uint64_t row_ids[CAPTURE_LOG_ROW_ID_COUNT];      // 8
    uint64_t parent_row_id;
    float    confidence;
    int32_t  status;                                 // 0 暫定 / 1 確定 / 2 送信済み
    char     session_id[CAPTURE_LOG_SESSION_CAPACITY];  // 64
};

CAPTURE_API HRESULT __cdecl CapturePollLogs(void* session, CaptureLogRecord* records,
    uint32_t capacity, uint32_t* count);
CAPTURE_API HRESULT __cdecl CapturePushLogs(void* session, const CaptureLogRecord* records,
    uint32_t count, uint32_t* pushed);
```

- 文字列は UTF-8 のまま渡し、C# 側で `Encoding.UTF8.GetString` により 1 回だけ変換する。
- メモリの所有権は呼び出し側。`CapturePollLogs` はキューから取り出してコピーするだけなので、DLL 側に寿命の取り決めが残らない。
- キューは有限（4096 件）とし、**フレームと違ってあふれたログを黙って捨てない**。捨てた件数を `CaptureStatus.logs_dropped` で返し、C# 側で集計が不完全な可能性を警告する。DPS は数値の合算なので、フレームの上書きと同じ扱いにすると値が静かに狂う。
- `CapturePushLogs` は DLL の外で作った行（テスト、リプレイ、将来の C# 側プロデューサ）を同じキューに積むためのもの。`CapturePollLogs` と対称にしておくと、ゲームを起動せずに C# 側の経路を検証できる。
- 推論との接続は `CaptureCreateOcr` / `CaptureProcessFrame` / `CaptureFinishOcr` / `CaptureDestroyOcr`。`CaptureProcessFrame` はキャプチャの最新フレームを**奪わずに**参照を 1 つ増やして推論へ渡す（プレビュー用の `CaptureAcquireFrame` と違い、上書きしない）。フレームが無いときは `S_FALSE`。

### 実装順序

1. `src/ocr/inference.cpp` の `LogPipeline` が返す `FrameReport::logs` をリングバッファに積む。（実装済み。`src/capture/log_queue.h` の `LogQueue` に `src/dll/ocr_session.cpp` の `QueueLogs` が積む）
2. `CapturePollLogs` を追加する（`CaptureEnumerateWindows` と同じ 2 パス方式）。（実装済み。`CapturePushLogs` と `CaptureStatus.logs_dropped` も同時に追加）
3. C# に `LogRecordReader`（P/Invoke）と `CombatEventParser`（`[GeneratedRegex]`）を置く。（実装済み。`BattleLogParser` が `[GeneratedRegex]` で解析し、`LogRecordReader` が JSONL を、`NativeLogRecord` + `NativeLogSource` が DLL のキューを読む。どちらも同じ `LogRecord` に揃う）
4. `src/ocr/evaluate_sends.py` の JSONL を C# の単体テストに食わせ、ゲームを起動せずに回帰テストする。（実装済み。`src/csharp/Ff14Dps.LogProcessing.Tests` が `TestData/sample_logs.jsonl` を読む）

現在のキャプチャは出力側で未取得の最新フレームを上書きする方式で、FPS 設定時にもフレームを間引く。キャプチャ頻度が低い場合や OCR が追いつかない場合、画面から消えたログ行を追跡で復元することはできない。行の見落としと遅延を実測し、キュー・処理頻度の方針を再検討する。

## C# 側のパース・集計・表示

- ログ種別ごとに正規表現や解析ルールを分け、言語設定・ログ形式・OCR 誤認識に応じて調整する。実行者、アクション、対象、ダメージ量、判別可能な属性、元の OCR 文字列や信頼度を構造化イベントとして保持する。（`BattleLogParser` と `CombatEvent` として実装済み）
- 未解析行も捨てずに扱い、解析失敗・低信頼・欠落を把握できるようにする。継続ダメージ、主語の省略、ペット、同名などの扱いは実際のログ例を基に検討する。（未解析行の計数と、結果のないアクション宣言の保持は実装済み。ペットの統合と同名の別人の区別は下記の 2 節で決定し、実装済み）
- 戦闘開始・終了、戦闘全体 DPS と直近 N 秒 DPS、分母の時間の定義を決める。キャプチャ時刻はログの発生時刻そのものではなく、スクロールや OCR の遅延・欠落を考慮する。（`DpsAggregator` の `Snapshot` と `SnapshotWindow`、`EncounterTracker` として実装済み）
- OCR 結果取得・パース・集計はバックグラウンドで実行し、GUI 更新は UI スレッドで行う。例えば 100〜250 ms ごとにスナップショットを反映し、グラフを毎イベント描き直さない。間隔は実測で調整する。（未着手）

### ペットの統合と同名の別人（2026-12-24 決定）

DPS メーターとして見たいのは「誰がどれだけ出したか」であり、ペットのダメージは持ち主の貢献として読むのが自然である。一方で、同名の別人を合算すると値が二重に膨らむ。この 2 つは別の仕組みで解く。

**同名の別人**は `ActorIdentity`（`名前@ワールド`）で分ける。ログには `icon_server` クラスが `@` として写るため、`model_ids.h` の変換で `名前@ワールド` の形になっている。区切りは**最後の `@` 1 つ**とし、前後に文字があるときだけワールドとして扱う（`A@` や `@Ultima` は名前の一部）。ワールド無しとワールド付きは**別の鍵**にし、推測で寄せない。片方しか出ていない相手を「同じ人だろう」と統合すると、別人を合算する危険の方が大きい。

**ペットの統合**は `PetRegistry` で行う。ペット名 → 持ち主の対応を登録し、`DpsAggregator` がペットのダメージを持ち主に合算する。合算した内訳は `ActorDps.PetDamage` に残すので、ペット分を除いた値も出せる。持ち主が分からないペットは登録だけして `ActorDps.IsPet = true` の別行為者として残す（捨てない）。`MergePets = false` で合算自体を止められる。

既定のペット名は日本語クライアントの 17 名（カーバンクル、トパーズ／ルビー／エメラルド・カーバンクル、イフリート／タイタン／ガルーダ・エギ、フェアリー、エオス、セレネ、オートタレット・ルーク／ビショップ、デミ・バハムート／フェニックス、ソーラー・バハムート／フェニックス、アヴァター）。名前はクライアントの言語に依存するため、`PetRegistry.Register` で外から足せる形にしてある。

### 戦闘の開始と終了（2026-12-24 決定）

`EncounterTracker` が判定する。時間は**外から与える**（`Update(nowMs)`、または次の `Add` の時刻）。DLL の `capture_time_ms` は「その行を確定した時刻」であって発生時刻ではないため、tracker の中で時計を読まない。

- 開始: `EncounterTrigger`（既定はダメージ・回復・敵視）に当たるイベントが来たとき。詠唱とバフだけでは開始しない。準備時間を戦闘時間に含めないため。
- 終了: `IdleTimeoutMs`（既定 30 秒）のあいだ対象のイベントが来なかったとき。`Add` の先頭で「前の戦闘の終了検出 → 必要なら開始 → 集計」の順に処理するので、呼び出し側が `Update` を呼ばなくても次のイベントで区切られる。
- 明示的な区切りが要る場面（全滅、フェーズ移行、手動リセット）は `Finish()` を使う。

30 秒という値は仮置きである。長い詠唱や移動で途切れないこと、全滅後にだらだら続かないことの両方を実ログで確認する必要がある（[PROJECT_STATUS.md](PROJECT_STATUS.md) の「未確定のまま残っている点」）。

## 今後の検証と実装順序

実装済みの範囲、検討中の論点、仮置きの値、今後の Phase と順序は [PROJECT_STATUS.md](PROJECT_STATUS.md) に集約しています。ここでは重複を避け、検証で見る指標だけを残します。

比較指標には、文字・数値の認識精度、二重計上・見落とし・別行の誤結合、未解析数、表示遅延、GPU／CPU 負荷を含める。実際の FF14 での動作と AMD の GPU での実測は別途必要。NVIDIA と Intel 内蔵 GPU では「本番の推論パイプライン」の節に実測値を記録している。
