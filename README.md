# FF14 GPU capture DLL

Windows.Graphics.Capture と Direct3D 11 を使い、FF14 のウィンドウ内の範囲を GPU フレームとして取得します。別途、静止画像を PP-OCRv6 で CPU 推論する検証プログラムと、キャプチャから YOLO・OCR までを接続した独立試験プログラムを用意しています。後者は DirectML の GPU 入力と、CPU 読み戻しを伴う EP 自動選択を試せます。キャプチャから OCR、確定したログ行の送信までの接続は DLL 内で実装済みです（`CaptureCreateOcr` / `CaptureProcessFrame` / `CapturePollLogs`）。バトルログのパースと DPS 集計は C# 側（`src\csharp`）に実装済みで、DLL の出力をそのまま読み込めます。GUI は WinUI3 の `src\csharp\DaitaiMeter`（だいたいめーたー）です。Windows 10 version 1903 以降と Direct3D 11 feature level 11.0 以上のハードウェアを対象とします。Windows のキャプチャ通知枠は表示されます。SDR のみを想定し、HDR の色変換には対応していません。排他的フルスクリーンは対象外です。

今後の OCR、行追跡、パース、集計の検討内容は [OCR_DESIGN.md](OCR_DESIGN.md) を参照してください。実装済み・検討中・仮置きの値・今後の実装順序は [PROJECT_STATUS.md](PROJECT_STATUS.md) にまとめています。仕様は [dps_ocr_spec.md](dps_ocr_spec.md) です。

## リポジトリ構成

```
ff14dpsdll/
├── ff14dpsdll.slnx            ソリューション
├── Directory.Build.props      全プロジェクト共通の設定（Windows ML の読み込み、インクルード パス）
├── Directory.Build.targets
├── model/                     推論モデルと辞書（Git 管理外の大きなファイルを含む）
├── sample/                    検証用の画像と録画
├── src/
│   ├── ff14dpsdll.vcxproj     DLL 本体のプロジェクト
│   ├── packages.config        NuGet パッケージ（Windows ML）
│   ├── capture/               キャプチャの実装と公開ヘッダー、ログキュー
│   ├── dll/                   DLL のエントリ ポイント、PCH、OCR セッション
│   ├── winml/                 Windows ML のヘッダー集約
│   ├── ocr/                   OCR・行構築・追跡の実装と検証用ツール
│   ├── tests/                 試験用のコンソール プログラムと Python テスト
│   └── csharp/                C# 側のログ処理（パース・DPS 集計・P/Invoke・CLI・テスト）
└── x64/, Release/, Debug/     ビルド出力（Git 管理外）
```

`src` 配下のサブフォルダは `Directory.Build.props` のインクルード パスに登録してあるため、`#include "capture_api.h"` のようにフォルダを付けずに参照できます。`src\ocr` と `src\tests` の間の参照は `../ocr/...` のように明示しています。

## ソリューション構成

`ff14dpsdll.slnx` は DLL 本体と、検証・試験用のプロジェクト、C# 側のログ処理をまとめています。ソリューション エクスプローラーでは `/src/`、`/src/ocr/`、`/src/tests/`、`/src/csharp/` のフォルダに分かれます。構成は `Debug`／`Release` と `x64`／`x86` です。

| プロジェクト | 出力 | プラットフォーム | 内容 |
|---|---|---|---|
| `src\ff14dpsdll.vcxproj` | `ff14dpsdll.dll` | x64 / x86 | キャプチャ DLL 本体。x64 のみ Windows ML の推論パイプラインを含む |
| `src\ocr\ep_probe.vcxproj` | `ep_probe.exe` | x64 | EP カタログと ONNX Runtime の EP 診断 |
| `src\ocr\ocr_sample.vcxproj` | `ocr_sample.exe` ほか | x64 | 静止画像 OCR と行構築・追跡のテスト。OpenCV が必要（ソリューションのビルド対象外） |
| `src\tests\capture_gpu_interop.vcxproj` | `ffxiv_dx11.exe` | x64 | キャプチャ → D3D12 共有・前処理の試験 |
| `src\tests\capture_yolo_ocr.vcxproj` | `ffxiv_dx11.exe` | x64 | キャプチャ → DirectML YOLO → DirectML OCR の試験。OpenCV が必要（ソリューションのビルド対象外） |
| `src\tests\ep_priority_tests.vcxproj` | `ep_priority_tests.exe` | x64 | EP 探索順のテスト |
| `src\tests\gpu_submit_wait_tests.vcxproj` | `gpu_submit_wait_tests.exe` | x64 | GPU 投入・待機のテスト |
| `src\tests\gpu_yolo_probe.vcxproj` | `gpu_yolo_probe.exe` | x64 | GPU 前処理と DirectML YOLO 入力の比較 |
| `src\tests\inference_check.vcxproj` | `inference_check.exe` | x64 | DLL の推論パイプラインの実測 |
| `src\tests\log_queue_tests.vcxproj` | `log_queue_tests.exe` | x64 | ログキューのテスト |
| `src\tests\offline_rows_tests.vcxproj` | `offline_rows_tests.exe` | x64 | オフライン行構築のテスト |
| `src\tests\track_state_tests.vcxproj` | `track_state_tests.exe` | x64 | 行追跡の状態機械のテスト |
| `src\tests\yolo_rows_tests.vcxproj` | `yolo_rows_tests.exe` | x64 | YOLO 出力から行への変換のテスト |
| `src\csharp\Ff14Dps.LogProcessing\Ff14Dps.LogProcessing.csproj` | `Ff14Dps.LogProcessing.dll` | AnyCPU | バトルログのパースと DPS 集計（.NET 8） |
| `src\csharp\Ff14Dps.Capture\Ff14Dps.Capture.csproj` | `Ff14Dps.Capture.dll` | AnyCPU | DLL の P/Invoke ラッパー（`CaptureClient`、`NativeLogSource`） |
| `src\csharp\Ff14Dps.Cli\Ff14Dps.Cli.csproj` | `Ff14Dps.Cli.dll` | AnyCPU | 録画した JSONL を読んで DPS を表示する CLI |
| `src\csharp\Ff14Dps.LogProcessing.Tests\Ff14Dps.LogProcessing.Tests.csproj` | `Ff14Dps.LogProcessing.Tests.dll` | AnyCPU | パース・集計の MSTest |
| `src\csharp\DaitaiMeter\DaitaiMeter.csproj` | `DaitaiMeter.exe` | x64 | WinUI3 のアプリ本体（だいたいめーたー） |
| `src\csharp\DaitaiMeter.Core\DaitaiMeter.Core.csproj` | `DaitaiMeter.Core.dll` | AnyCPU | 名寄せ・行生成・設定・クールダウン（UI 非依存） |
| `src\csharp\DaitaiMeter.Core.Tests\DaitaiMeter.Core.Tests.csproj` | `DaitaiMeter.Core.Tests.dll` | AnyCPU | 上記の MSTest |

`DaitaiMeter` を除く C# のプロジェクトは `AnyCPU` で、`x64`／`x86` のどちらの構成でもビルドされます。`DaitaiMeter` は x64 専用で、ソリューションの x64 構成からプロジェクトの x64 構成へ対応付けています。x64 専用のプロジェクトは、ソリューションの `x86` 構成ではビルドされません。`x86` では DLL 本体は Windows ML を使わないキャプチャのみの構成になります。`src\ocr\inference.cpp` も `Win32` ではコンパイル対象から外れます。

`src\ocr\ocr_sample.vcxproj` と `src\tests\capture_yolo_ocr.vcxproj` は OpenCV を必要とし、`OpenCvDir`（または環境変数 `OPENCV_DIR`）が未設定の場合はビルド時にエラーになります。そのため、この 2 つはソリューションのビルド対象から外してあります（`.slnx` の `<Build Solution="*|x64" Project="false" />`）。ソリューション エクスプローラーには表示され、ソリューションのビルド・リビルドではスキップされます。OpenCV を用意した環境で個別にビルドしてください。

```powershell
msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="<OpenCV の install ディレクトリ>"
```

DLL 本体（`src\ff14dpsdll.vcxproj`）とそれ以外のプロジェクトは OpenCV に依存しないため、OpenCV が無くてもソリューションのビルド・リビルドは通ります。`src\ocr\ocr_sample.vcxproj` はビルドスイッチで複数のテスト実行ファイルを出力します。詳細は「行構築・追跡のテストとオフライン再生」を参照してください。

## ビルドと C# からの利用

Visual Studio の C++ ワークロードと Windows SDK を使って `src\ff14dpsdll.vcxproj` をビルドします。x64 の場合は先にソリューションの NuGet パッケージを復元してください。DLL と C# アプリのアーキテクチャを一致させてください。C# 側のラッパーは `src\csharp\Ff14Dps.Capture` にあり、`Ff14Dps.Capture.csproj` を参照して使います。DLL を実行ファイルから読み込める場所に配置してください。C# 10 以降を想定しています。

1. `CaptureClient.GetWindows()` で `ffxiv_dx11.exe` の表示中のトップレベルウィンドウを列挙し、複数ある場合はユーザーが選択します。ゲームを管理者権限で実行している場合、プロセス情報にアクセスできず列挙できないことがあります。
2. `new CaptureClient()` でセッションを作成し、選択した `Hwnd` と `CaptureRect` を `Start` に渡します。開始時に最小化されているウィンドウは拒否します。
3. `GetStatus()` を定期的に取得します。`Running == 0` かつ `Error < 0` の場合は HRESULT としてエラーを表示します。ウィンドウ終了、矩形が範囲外になったリサイズ、GPU デバイス喪失などが対象です。エラーを検出したら `Stop()` を呼び、セッションのリソースを解放してください。
4. `Stop()` で停止し、不要になったら `Dispose()` します。再開時には再度 `Start` します。開始・停止・破棄は同じセッションに対して同時実行せず、呼び出し側で直列化してください。

### フレームレート

デフォルトは制限なしです。C# から `capture.SetFrameRate(60);` のように 1〜240 FPS を指定でき、開始前・実行中のどちらでも変更できます。`capture.SetFrameRate(0);` で制限を解除します。設定は停止・再開後も保持されます。範囲外はエラーです。

指定値は、Windows が提供したフレームのうち GPU 処理に進める頻度の**目標上限**です。キャプチャ自体の更新頻度は変更しません。フレームの時刻に基づいて間引くため、短時間の間隔は一定ではありません。描画更新がない場合やソース FPS、GPU 処理能力が不足する場合は指定値に達せず、同じ画像を補間して埋めることもありません。たとえばログが頻繁にスクロールする場合、間引きによるログの見落としに注意してください。`FramesReceived` は間引き後に処理した数で、`FramesReplaced` は未取得の出力が次の出力に置き換えられた数です。間引いた数は含みません。

範囲はキャプチャ対象フレームの左上を `(0,0)` とする **物理ピクセル単位**の `X, Y, Width, Height` です。ウィンドウ枠を含むフレーム座標であり、クライアント座標や WPF の DIP ではありません。UI でドラッグ選択を行う場合の座標変換は UI 側で行ってください。矩形はフレーム全体に収まる必要があります。リサイズ後に範囲が収まらなくなった場合は処理を停止し、エラーを返します。`CaptureStatus` の幅・高さは直近のフレーム全体のサイズです。

## WinUI3 アプリ（だいたいめーたー）

`src\csharp\DaitaiMeter` が WinUI3 のアプリ本体です。既定では非パッケージ（`WindowsPackageType=None`）かつ Windows App SDK 自己完結で動くため、MSIX の配置やランタイムのインストールは不要です。同じソースから MSIX パッケージも作れます（[MSIX パッケージを作る](#msix-パッケージを作る)）。

### Visual Studio で実行する

1. ソリューション エクスプローラーで `DaitaiMeter` を右クリックし、**スタートアップ プロジェクトに設定**します。
2. ツール バーのソリューション プラットフォームを **x64** にします。`DaitaiMeter` は x64 専用で、`x86` 構成ではビルド対象から外れています。
3. **F5**（デバッグ）または **Ctrl+F5**（デバッグなし）で起動します。

`DaitaiMeter` は `DISABLE_XAML_GENERATED_MAIN` を定義して `Program.cs` の `Main` から起動します。`Properties\launchSettings.json` に `commandName: "Project"` のプロファイル（`DaitaiMeter (Unpackaged)`）を置いてあるため、デバッガーは実行ファイルをそのまま起動して `Main` にアタッチします。MSIX の配置や特別なデバッグ構成は要りません。

ネイティブ DLL は `x64\<構成>\ff14dpsdll.dll` をビルド後に出力へコピーします（`CopyNativeDll` ターゲット）。見つからない場合はビルド時に警告が出るので、先に `src\ff14dpsdll.vcxproj` をビルドしてください。デモ表示だけを試す場合は DLL が無くても起動できます。

推論モデルと辞書（`best_fp16.onnx`、`PP-OCRv6_small_rec_argmax_fp16.onnx`、`ppocrv6_dict.txt`）は、リポジトリの `model` から出力の `model` フォルダーへ自動でコピーします（`Content` の `CopyToOutputDirectory`）。アプリは実行ファイルの隣の `model` を探すため、モデルの場所を設定する必要はありません。リポジトリにモデルが無い場合はビルド時に警告が出ますが、デモ表示は動きます。

### コマンド ラインで実行する

```powershell
dotnet build src\csharp\DaitaiMeter\DaitaiMeter.csproj -c Debug
src\csharp\DaitaiMeter\bin\Debug\net10.0-windows10.0.26100.0\win-x64\DaitaiMeter.exe
```

Visual Studio からビルドした場合は `bin\x64\Debug\...` の下に出ます。

### MSIX パッケージを作る

Microsoft Store に出す形のパッケージは、`PackageBuild=true` を付けたときだけ作ります。既定のビルドは今までどおり非パッケージのままです。

```powershell
msbuild src\csharp\DaitaiMeter\DaitaiMeter.csproj /p:Configuration=Release /p:Platform=x64 /p:PackageBuild=true
```

`src\csharp\DaitaiMeter\AppPackages\` に次の 2 つが出ます。

| 出力 | 用途 |
|---|---|
| `DaitaiMeter_1.0.0.0_x64.msixupload` | パートナー センターへのアップロード用 |
| `DaitaiMeter_1.0.0.0_x64_Test\DaitaiMeter_1.0.0.0_x64.msix` | 手元での動作確認用 |

`PackageBuild=true` は `WindowsPackageType=MSIX`、`EnableMsixTooling=true`、`GenerateAppxPackageOnBuild=true`、`UapAppxPackageBuildMode=StoreUpload`、`AppxBundle=Never` を設定し、`Package.appxmanifest` と `Assets\*.png` を有効にします。署名はしません（`AppxPackageSigningEnabled=false`）。ストア用の署名はパートナー センターが行います。

ネイティブ DLL は `CopyNativeDll` が `AfterTargets="Build"` でコピーするため、そのままではパッケージに入りません。`AddNativeDllToAppxPayload` ターゲットが `_ComputeAppxPackagePayload` の前に `AppxPackagePayload` へ追加します。

証明書なしで手元で動かす場合は、`.msix` をフォルダーに展開して登録します（`AllowAllTrustedApps` が有効な開発機が前提です）。

```powershell
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::ExtractToDirectory("...\DaitaiMeter_1.0.0.0_x64.msix", "$env:TEMP\dm_layout")
Add-AppxPackage -Register "$env:TEMP\dm_layout\AppxManifest.xml"
Start-Process "shell:AppsFolder\DaitaiMeter_45ye5k79z9p4e!App"
```

ストアに出す前に決めることが残っています。

- `Package.appxmanifest` の `Identity/Publisher` をパートナー センターで取った値に合わせる（今は `CN=DaitaiMeter` の仮置き）。
- キャプチャの黄色い枠を消すには制限付き機能 `graphicsCaptureWithoutBorder` の申請が必要です。今のネイティブ側は `GraphicsCaptureSession.IsBorderRequired` を呼んでいないため、枠は出たままです。
- `AppLinks.GitHub` は仮の URL です。リポジトリを公開したら差し替えてください。
- ライセンスを決めて `LICENSE` を追加する（今はリポジトリに無く、設定画面の「ライセンス」は概要の表示だけです）。
- モデル 3 ファイルで約 52 MB、パッケージ全体で約 108 MB です。ストアの上限には収まりますが、モデルの再配布条件を確認してください。

設定は `%LOCALAPPDATA%\DaitaiMeter\settings.json` に置くため MSIX で仮想化されず、パッケージ版と非パッケージ版で同じ設定を共有します。

### 画面

- **DPS**: 1 位を 100% とした割合バーで表示します。既定では「パーティ平均」と、設定で名前を登録した人だけを出します。登録していない場合は平均の 1 行だけです。「詳細」を押すと他のメンバーが DPS の高い順に開きます。「最前面」でこの画面だけを常に手前にできます。
- **設定**: キャプチャ範囲・FPS・表示名・常に手前・GPU の探索結果・情報（だいたいめーたーについて、ライセンス、寄付、GitHub）を扱います。

### キャプチャ範囲と FPS

設定画面の「FF14 のウィンドウを探す」で対象を決めたあと、「範囲をマウスで選ぶ」を押すと、FF14 のウィンドウの上に選択用の枠が出ます。ドラッグするか、始点と終点を 2 回クリックすると、その範囲が X・Y・幅・高さに入って保存されます。Esc か右クリックで取りやめます。

選択中はゲームの画面がそのまま見えるように、窓を 2 枚使っています。入力用の窓は `LWA_ALPHA` を 1 にしてほぼ見えなくし、マウスだけを受けます。選択枠の窓は `LWA_COLORKEY` でマゼンタを抜くので、枠と大きさの表示だけが不透明に描かれます。1 枚で済ませると、色キーで抜いた部分はクリックも透過してしまいマウスを受けられません。

キャプチャ FPS の既定は 30 です。以前のバージョンの設定ファイル（`version: 1`）を読んだ場合は、当時の既定値 10 を 30 に読み替えます。明示的に設定した値はそのまま残します。

### GPU の使用（Windows ML）

検出と OCR を GPU で行うかどうかのチェックボックスはありません。起動時に Windows ML を調べ、`src\ocr\ep_select.h` の優先順（dGPU は TensorRT-RTX → AMDGPU → OpenVINO → DirectML、iGPU は OpenVINO → DirectML、NPU は OpenVINO → VitisAI → DirectML、最後に CPU）で実行プロバイダーを選びます。GPU があれば検出も OCR も GPU で動きます。

探索とエンジンの準備はバックグラウンドで行い、結果を設定画面の「GPU (Windows ML)」に表示します。「もう一度調べる」でやり直せます。キャプチャ範囲がまだ決まっていないときは、エンジンの準備を「計測開始」まで遅らせます（入力サイズが決まらないため）。準備が終わるまで「計測開始」は待ちます。

ネイティブ DLL は `src\packages.config` の `Microsoft.Windows.AI.MachineLearning` のヘッダーでビルドし、C# 側は `Microsoft.WindowsAppSDK.ML` が固定する同じバージョンの ONNX Runtime を配置します。**この 2 つのバージョンは必ず一致させてください。** ずれると `OrtGetApiBase()->GetApi()` が `null` を返し、最初の推論呼び出しでアクセス違反になります。`Microsoft.WindowsAppSDK.ML` は特定のバージョン以外を拒否するので、C# 側に合わせて `packages.config` を下げるのが正しい直し方です。

### 名前と設定

名前は既定で `Player A`、`Player B` … と取得順に割り当てます。設定で登録した名前とは、レーベンシュタイン距離が 90% 以上一致したときだけ同一人物とみなします（OCR の読み違い対策）。表示名の変更には 24 時間のクールダウンがあります。

設定は `%LOCALAPPDATA%\DaitaiMeter\settings.json` に保存し、次回起動時に読み込みます。ウィンドウの大きさも保存します。

「デモ」ボタンは DLL を使わずに合成ログで表示を確認するためのものです。メンバーの強さは乱数で決まり、数秒ごとに引き直されるので順位は固定ではなく、入れ替わる様子も確かめられます。サンプル動画や画像は同梱していません。実キャプチャを使う場合は「計測開始」を押します。

## C# 側のログ処理

`src\csharp` に、DLL が出力するバトルログのレコードを解釈して DPS を集計するライブラリを置いています。パーサーを C# に置く理由と、DLL との責務の分け方は [OCR_DESIGN.md](OCR_DESIGN.md) の「C++ DLL と C# の境界」を参照してください。

| 型 | 内容 |
|---|---|
| `LogRecord` | DLL が返す 1 ログ行。`send_id`、`text`、`damage_type`、`uncertain` などをそのまま保持します |
| `NativeLogRecord` | DLL の `CaptureLogRecord` と同じメモリ配置の構造体（1488 バイト）。`ToLogRecord` / `FromLogRecord` で `LogRecord` と相互変換します |
| `LogRecordReader` | `log_worker` が書いた JSONL を読み、`frame` と `finish` の `logs` を取り出します。壊れた行は読み飛ばします |
| `BattleLogParser` | 1 行を `CombatEvent` に変換します。ダメージ、回復、バフの付与・終了、詠唱、敵視を扱い、解釈できなかった行は `LogLineKind.Unparsed` として報告します |
| `ActorIdentity` | 行為者の鍵。`名前@ワールド` を名前とワールドに分けて持つため、同名の別人を混ぜません |
| `PetRegistry` | ペット名から持ち主を引く表。持ち主不明のペットも登録できます |
| `DpsAggregator` | `CombatEvent` を `ActorIdentity` ごとに合算し、`DpsSnapshot` を返します。`SnapshotWindow` で直近 N ミリ秒だけを集計できます。`Pets` に登録されたペットのダメージは持ち主に合算します |
| `EncounterTracker` | 出来事の流れから戦闘の開始と終了を判定し、戦闘ごとの `Encounter` を残します |
| `CaptureClient` | `src\csharp\Ff14Dps.Capture` の P/Invoke ラッパー。ウィンドウ列挙、開始・停止、状態取得、`PollLogs` / `PushLogs`、`CreateOcr` |
| `NativeLogSource` | `CaptureClient` からログをバッチで引く薄いラッパー。`Poll` / `PollAll` / `Push` と、あふれた件数を公開します |

`BattleLogParser` は、結果の書かれていないアクション宣言（`<名前>の「<アクション>」`）を 5 秒間だけ保持し、直後のソースなしダメージ（継続ダメージなど）に補います。`⇒` で 1 レコードに結合された複数のログは分割して扱います。

### DLL から直接ログを受け取る

`CaptureCreateOcr` で作った OCR セッションは、確定したログ行を DLL 内のキューに積みます。C# 側は `CapturePollLogs` で取り出します。ファイルを経由せずにゲームから直接読む場合はこちらを使います。

```csharp
using var client = new CaptureClient();
client.Start(hwnd, rect);
using var ocr = client.CreateOcr(new CaptureOcrConfig { ModelDirectory = modelDir });
using var source = new NativeLogSource(client);

while (running)
{
    ocr.ProcessFrame();
    foreach (var record in source.Poll())
    {
        foreach (var combatEvent in parser.Parse(record))
        {
            tracker.Add(combatEvent);
        }
    }
}
```

キューは 4096 件で、あふれた件数は `CaptureStatus.LogsDropped` で分かります。フレームは上書きして構いませんが、ログは数値の合算に使うため黙って捨てません。`LogsDropped` が増え続ける場合は `Poll` の間隔を短くしてください。

### ペットの統合と同名の別人

バトルログの行為者名は、クロスワールドの相手にだけ `@ワールド名` が付きます。`ActorIdentity` はこれを分けて持つので、`A@Ultima` と `A@Bahamut` は別の行為者として集計されます。ワールドが付いていない行は名前だけでまとめます。名前からワールドを推測して寄せると別人を混ぜる危険の方が大きいため、補正はしません。

ペットのダメージは `ペット名の「アクション」…ダメージ` として現れ、名前だけでは持ち主が分かりません。`DpsAggregator.Pets` に `Register("カーバンクル", "A@Ultima")` のように登録すると、そのダメージは `A@Ultima` に合算され、内訳が `ActorDps.PetDamage` に入ります。持ち主が分からないペットは `RegisterUnknown` で登録でき、その場合はプレイヤーと混ぜず `ActorDps.IsPet` を立てて別の行為者として報告します。`MergePets` を `false` にすると統合しません。

### 戦闘の開始と終了

`EncounterTracker` は、`EncounterTrigger`（既定はダメージ・回復・敵視）に該当する出来事が来たときに戦闘を開始し、`IdleTimeoutMs`（既定 30 秒）のあいだ何も起きなければ終了します。時間は外から与えるため、`Update(nowMs)` を定期的に呼ぶか、次の出来事が来た時点で判定させます。終了した戦闘は `Completed` に残り、`EncounterStarted` / `EncounterEnded` で通知されます。

### 録画したログで試す

`src\tests` のオフライン再生が書いた JSONL をそのまま読めます。

```
dotnet run --project src\csharp\Ff14Dps.Cli -- <replay.jsonl> [options]
```

| オプション | 内容 |
|---|---|
| `--window <秒>` | 全体の DPS に加えて直近 N 秒の DPS も表示します |
| `--unparsed` | 解釈できなかった行を一覧します |
| `--idle <秒>` | 戦闘終了とみなす無通信時間（既定 30 秒） |
| `--pet <ペット>=<持ち主>` | ペットと持ち主を対応づけます（複数指定可） |
| `--default-pets` | 標準的なペット名を持ち主不明として登録します |
| `--no-encounters` | 戦闘ごとの内訳を表示しません |

解釈できなかった行は捨てずに数えているため、OCR の精度を上げる対象を見つけるのに使えます。

### テスト

```
dotnet test src\csharp\Ff14Dps.LogProcessing.Tests\Ff14Dps.LogProcessing.Tests.csproj
```

`TestData\sample_logs.jsonl` は実際の `log_worker` 出力から抜き出した行で、表記揺れと OCR の誤りを含みます。個々の表記は `BattleLogParserTests`、取りこぼしの有無は `SampleReplayTests` で確認します。

## 後段のネイティブ GPU 処理

`capture_api.h` の `CaptureAcquireFrame` は未取得の最新フレームを取り出します。新しいフレームがなければ `S_FALSE`、取得成功なら `ID3D11Texture2D*` とメタデータを返します。呼び出し側が COM 参照を所有するため、使用後に `Release()` してください。フレームは `DXGI_FORMAT_R8G8B8A8_UNORM`、矩形サイズ、1 mip、1 サンプルで、シェーダーリソースとして読めます。GPU テクスチャであり CPU への読み戻しは行いません。

各フレームは独立したテクスチャで、キャプチャ側によって再利用・上書きされません。取得されずに新しいフレームで置き換えられた回数は `frames_replaced` に記録されます。後続処理が保持するテクスチャの数は呼び出し側で制限してください。`system_relative_time_100ns` は Windows Graphics Capture の QPC 基準の時刻で、経過時間の比較に利用できます。

出力テクスチャの `GetDevice` で取得した **同一 D3D11 デバイスの immediate context** で後続コマンドを投入すれば、キャプチャ側の処理に続く順序で実行できます。context はマルチスレッド保護を有効にしていますが、複数の context 操作を一まとまりにする場合は `ID3D11Multithread::Enter/Leave` で同期してください。`Flush` は GPU 完了待ちではありません。別デバイス、D3D12、CUDA または Windows ML に渡す場合は共有方法・アダプターの一致・GPU 同期を別途実装し検証する必要があります。現在は高性能設定のハードウェアアダプターを選択し、その LUID をフレーム情報に返します。GPU を明示的に指定する API は未実装です。

## Windows ML の準備

参照リポジトリと同じ `Microsoft.Windows.AI.MachineLearning` 2.6.93 を `src\packages.config` に指定し、`Directory.Build.props`／`Directory.Build.targets` から x64 ビルドに読み込んでいます。バージョンは `packages.config` から自動で読み取るため、NuGet でパッケージを更新しても `Directory.Build.props` を書き換える必要はありません。パッケージの公式ヘッダーは NuGet 復元時に取得し、ソースツリーにコピーしません。復元先はソリューション直下の `packages` です。Visual Studio の「NuGet パッケージの復元」、または Visual Studio 開発者コマンドプロンプトから次のコマンドで復元できます。

```powershell
msbuild ff14dpsdll.slnx /t:Restore /p:RestorePackagesConfig=true /p:Platform=x64
```

`winml_headers.h` は参照リポジトリと同じ `winml/onnxruntime_cxx_api.h` と `WinMLEpCatalog.h` をまとめています。`src\tests\winml_headers_compile.cpp` は x64 ビルド時にヘッダーのコンパイルを確認します。Windows ML パッケージが提供する x64 用ライブラリがリンク設定に入り、パッケージの targets が `onnxruntime.dll`、`Microsoft.Windows.AI.MachineLearning.dll`、`DirectML.dll` をビルド出力に配置します。将来推論を利用する配布時には、これらと実行プロバイダーの配置を C# アプリ側でも確認してください。Win32 は従来どおりキャプチャのみで、Windows ML は利用できません。

従来の静止画 OCR 検証プログラム（`src\ocr\ocr_sample.vcxproj`）は Windows ML に含まれる ONNX Runtime の CPU EP を使います。GPU テクスチャから推論入力への変換・同期は `src\ocr\inference.cpp` に実装済みで、`CaptureCreateOcr` から使われます。

Windows ML 自体の対応 OS と、Windows ML の EP カタログから取得するハードウェア最適化 EP の対応 OS は異なります。Microsoft の現行資料では後者は Windows 11 24H2 以降が必要です。使用する EP・ドライバーごとに NVIDIA、AMD、Intel の実機検証が必要です。

### EP と DirectML の試験

`src\ocr\ep_probe.vcxproj` は既存のキャプチャ・OCR とは独立した診断用プログラムです。カタログの EP 名・準備状態と ONNX Runtime の利用可能 EP を表示します。既定の比較は DirectML の高性能 GPU 設定を使用し、EP のダウンロードや登録は行いません。カタログの状態は `0=Ready`、`1=NotReady`、`2=NotPresent` です。セッションのグラフ割り当てを表示し、DirectML に割り当てられたノードがない場合は失敗します。CPU への割り当てノードも表示します。最適化前後のノード数は一致するとは限りません。

Visual Studio 開発者 PowerShell での実行例（Python の NumPy と OpenCV が必要）:

```powershell
msbuild .\src\ocr\ep_probe.vcxproj /p:Configuration=Release /p:Platform=x64
python .\src\ocr\ep_smoke.py <ログ領域の画像.png>
python .\src\ocr\ep_smoke.py <ログ領域の画像.png> --mode auto
# EP のダウンロード・インストールを許可する場合
python .\src\ocr\ep_smoke.py <ログ領域の画像.png> --mode auto-install
msbuild .\src\tests\ep_priority_tests.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\ep_priority_tests\ep_priority_tests.exe
python .\src\tests\ep_smoke_test.py
```

`auto`／`auto-install` はモデルごとに dGPU の TensorRT-RTX（NVIDIA）、MIGraphX（AMD）、OpenVINO（Intel）、DirectML、次いで iGPU の OpenVINO（Intel）・DirectML、NPU の QNN・Vitis AI・OpenVINO、最後に CPU の順で試します。存在しないベンダーやデバイスの候補は飛ばし、EP 登録・セッション生成・推論が失敗した場合、または選択 EP にノードが割り当てられなかった場合は理由を表示して次へ進みます。各成功候補の実際のノード割り当てとデバイスを表示します。`auto` は Ready の EP のみ登録し、`auto-install` は参考プロジェクトと同様に必要な EP の準備（ダウンロード・インストールを含む）を行います。D3D12 の UMA を iGPU とみなす分類は目安です。同じ GPU 識別子が複数ある場合など、カタログ EP の対象を特定できない場合は安全のためその候補を飛ばします。TensorRT-RTX の診断プロファイルはその実行の入力形状に固定されるため、可変幅 OCR の別幅へのセッション再利用を保証しません。

実機（RTX 4070 Ti SUPER）では `auto-install` で TensorRT-RTX を準備し、動画由来のタイムスタンプなし・あり画像各1枚について YOLO の CPU 候補をそれぞれ 45/45、59/59 件対応付け、各画像から1領域の OCR 文字列が CPU と一致しました。これは正解率の評価ではありません。AMD、Intel、NPU および異常時の実機フォールバックは未検証です。

`ep_smoke.py` は `best_fp16.onnx` と `PP-OCRv6_small_rec_fp16.onnx` を使い、同一画像の YOLO 出力を CPU と指定モードの EP 間で比較します。信頼度 0.25 以上の候補について同クラス・IoU 0.90 以上を貪欲に対応付け、未対応があれば失敗します。CPU の検出結果から最大の文字領域を一つ切り出し、OCR の出力文字列も比較します。数値・出力順の差や閾値付近の候補で失敗することがあり、正解率の測定ではありません。画像と出力には名前などが含まれます。

この試験は CPU メモリの入力・出力テンソルを使用し、キャプチャ接続・GPU 内ゼロコピー・キャプチャとのアダプター LUID の一致・転送量・処理速度は検証しません。自動選択は下記のキャプチャ→GPU テンソル試験や DLL 本体にはまだ接続しておらず、そちらは DirectML 固定です。DirectML の割り当てと一部 CPU ノードが共存する場合があります。CPU へのフォールバックは明示表示され、GPU のみで完結したことを意味しません。

### キャプチャから D3D12 への共有・前処理試験

`src\tests\capture_gpu_interop.vcxproj` は DLL と独立した手動試験です。テスト用 `ffxiv_dx11.exe` の三色ウィンドウをキャプチャし、D3D11 デバイス、フレーム情報、D3D12 デバイスのアダプター LUID を照合します。取得したテクスチャを共有テクスチャに GPU コピーし、共有フェンスで D3D12 のキューを待機させた後、80×60 画素の RGB を CPU に読み戻して検証します。GPU 終了待ちにも CPU を使います。インタラクティブな Windows デスクトップ、D3D11.4 対応デバイス、共有リソースとフェンスに対応した GPU が必要です。

```powershell
msbuild .\src\ff14dpsdll.vcxproj /p:Configuration=Release /p:Platform=x64
msbuild .\src\tests\capture_gpu_interop.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\capture_gpu_interop\ffxiv_dx11.exe (Resolve-Path .\x64\Release\ff14dpsdll.dll).Path (Resolve-Path .\model\best_fp16.onnx).Path
```

続いて同じ画像の 80×60、40×60、79×59 の左上部分を使い、D3D12 compute shader で YOLO 用の 640×640 レターボックス・RGB・NCHW float32 テンソルを生成します。出力全要素を読み戻し、双一次補間・8 bit 丸め・パディング値 114 の CPU 計算と比較します。許容誤差は 1/255 + 0.000001 です。これは試験用実装です。

モデルを指定した場合、80×60 の GPU テンソルを同じ D3D12 デバイス・キューの DirectML YOLO に入力し、CPU に出力を取得して形状と有限性を確認します。モデルの引数を省略すると従来どおり前処理までを検証します。RTX 4070 Ti SUPER では DirectML 426 ノード、CPU 1 ノードが割り当てられました。

これは一回の合成画像に対する試験で、本番パイプラインへの組み込み、実画像でのキャプチャから YOLO と OCR の一貫動作、複数フレームや複数 GPU の検証ではありません。テクスチャとテンソルの CPU 読み戻し・GPU 完了待ちは検証用で、ゼロコピーや性能を証明するものではありません。

### GPU 前処理と DirectML YOLO 入力の比較

`src\tests\gpu_yolo_probe.vcxproj` と `src\tests\gpu_yolo_compare.py` は独立した実画像試験です。Python が画像を CPU で読み、RGBA を GPU にアップロードします。D3D12 compute shader の出力バッファを、同一デバイス・キューで作成した DirectML EP に GPU テンソルとして渡し、YOLO 出力は CPU に取得します。試験用に入力テンソルも CPU に読み戻し、同じテンソルで CPU EP と既存の CPU メモリ入力 DirectML EP を実行します。D3D12 と DirectML は同一デバイスですが、既存 EP 試験側の LUID は確認していません。試験中は入力・出力ファイルを一時ディレクトリに置くため、画像に含まれる名前等の扱いに注意してください。

```powershell
msbuild .\src\ocr\ep_probe.vcxproj /p:Configuration=Release /p:Platform=x64
msbuild .\src\tests\gpu_yolo_probe.vcxproj /p:Configuration=Release /p:Platform=x64
python .\src\tests\gpu_yolo_compare.py <画像1.png> <画像2.png>
python .\src\tests\gpu_yolo_compare_test.py
```

DXGI のアダプター番号は `--adapter` で指定します。信頼度 0.25 以上、同クラス・IoU 0.90 以上の貪欲な矩形対応で比較し、未対応があればすべての画像を処理した後にエラー終了します。矩形の候補一致であり正解精度の評価ではありません。RTX 4070 Ti SUPER 上の動画からの4画像では、同一 GPU 前処理入力を使用した DirectML の CPU バッファ入力と GPU バッファ入力はそれぞれ 103/103、59/59、45/45、46/46 が対応しました。OpenCV 前処理＋CPU EP と GPU 前処理＋DirectML の比較は最初の画像で 102 対 103 件、102 件が対応し、残り3画像はすべて対応しました。最初の画像の未対応 GPU 候補はクラス5、信頼度約0.803で、最も重なる CPU 側の同クラス候補は約0.201でした。同一テンソルで CPU EP と比較しても差が残ったため、前処理差だけでは説明できません。原因や正解は未特定です。4画像で GPU 前処理と OpenCV の入力テンソルは最大約 1/255 異なりました。

この試験では実行グラフの DirectML 426 ノードに対し CPU に `Mod` 1 ノードが割り当てられました。この比較単体ではキャプチャからの接続、OCR、モデル全体の GPU 完結、複数 GPU、実行速度・転送量は検証していません。

### キャプチャ → DirectML YOLO → DirectML OCR の試験

`src\tests\capture_yolo_ocr.vcxproj` は既存 DLL と独立した試験用コンソールです。D3D11 キャプチャから同じ LUID の D3D12 共有テクスチャへ GPU コピーし、共有フェンスで同期します。GPU シェーダーで YOLO 入力を生成し、DirectML の YOLO 結果を CPU で矩形に変換してから、同じ共有テクスチャの文字領域を GPU で切り出し・BGR 正規化し、同じデバイス・キューの DirectML OCR に GPU バッファとして渡します。YOLO と OCR の結果は CPU に取得し、OCR の CTC 復号も CPU で行います。

```powershell
msbuild .\src\tests\capture_yolo_ocr.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="D:\opencv-4.13.0_build_for_wol2\install"
msbuild .\src\tests\yolo_rows_tests.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\yolo_rows_tests\yolo_rows_tests.exe
msbuild .\src\tests\gpu_submit_wait_tests.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\gpu_submit_wait_tests\gpu_submit_wait_tests.exe
.\x64\Release\capture_yolo_ocr\ffxiv_dx11.exe (Resolve-Path .\x64\Release\ff14dpsdll.dll).Path (Resolve-Path .\model\best_fp16.onnx).Path (Resolve-Path .\model).Path <検証画像.png>
python .\src\tests\capture_yolo_ocr_test.py <検証画像1.png> <検証画像2.png> --frames 2
```

検証画像モードでは画像を表示したテストウィンドウをキャプチャし、画素と YOLO テンソルを CPU に読み戻して検証します。YOLO が検出したテキストの GPU OCR と CPU OCR の文字列も比較し、相違がある場合はエラー終了します。`--gpu-only` を画像パスの後に付けると、比較のための画像とテンソルの CPU 読み戻しを省略します。Python テストは各画像で両モードを実行し、出力された検出と結合結果を比較します。別プロセスの FF14 ウィンドウを試す場合は、画像パスの代わりに `--window <HWND> <x> <y> <width> <height>` を指定します。矩形はキャプチャフレームの画素座標です。ウィンドウは表示中である必要があります。`--frames N`（1～1000、既定1）を指定すると同一キャプチャセッションで N フレームを処理し、フレーム番号、時刻と処理間にスキップされた枚数を出力します。

自動 EP 選択の試験は、画像パスまたは `--window` の引数の後に `--ep-auto`（準備済みのみ）または `--ep-auto-install`（EP のダウンロード・インストールを行う場合あり）を指定します。優先順と候補の失敗表示は上記の EP 診断と同じで、YOLO と OCR をそれぞれ選択します。この経路はキャプチャ画像と GPU 前処理後の YOLO テンソルを CPU に読み戻し、OCR の切り出し・前処理と両モデルの入出力に CPU メモリを使用します。EP によるデバイス転送も発生し得るため GPU 内完結ではなく、`--gpu-only` とは併用できません。キャプチャと推論の GPU は異なる場合があります。成功したセッションは最大8個を保持し、TensorRT-RTX の OCR は入力幅ごとの固定プロファイルを使用するため、幅が多いと再作成が頻発し、実時間処理を保証できません。

```powershell
.\x64\Release\capture_yolo_ocr\ffxiv_dx11.exe (Resolve-Path .\x64\Release\ff14dpsdll.dll).Path (Resolve-Path .\model\best_fp16.onnx).Path (Resolve-Path .\model).Path <検証画像.png> --ep-auto-install
python .\src\tests\capture_yolo_ocr_test.py <検証画像.png> --compare-auto ep-auto
```

試験環境では、タイムスタンプなし動画の1画像で26領域、タイムスタンプ付き動画の2画像で28領域と35領域の DirectML OCR 文字列が CPU 参照と一致しました。自動選択では RTX 4070 Ti SUPER 上の TensorRT-RTX で、タイムスタンプなし・あり画像各1枚の結合行と理由が DirectML と一致しました。ただしタイムスタンプあり画像では1行の `＆`／`&` に文字差があり、NFKC 正規化後のみ一致しました。比較テストは既定では厳密一致を要求し、明示的に `--allow-nfkc-differences` を付けた場合のみ正規化後の一致を許容し、差の件数を表示します。これは正解率の評価ではなく、他の画像では GPU と CPU の補間・推論差によって認識結果が変わり得ます。実際の FF14 画面、他の GPU、回転領域、リサイズやデバイス喪失は未検証です。

試験中に処理結果を出力後、プロセスが終了しない現象が発生しました。キャプチャの終了をウィンドウ破棄より先に変更した後の16回の反復試行では再現していませんが、根本原因は未特定です。Python テストは無期限の待機を避けるためタイムアウトを設けています。明示的に投入する D3D12 コマンドは、フェンスとイベントを投入前に準備し、タイムアウト後も GPU 完了またはデバイス喪失を確認するまでリソースを保持してからエラーにします。GPU が停止したままデバイス喪失を通知しない場合など、待機は無期限になり得ます。DirectML 内部を含む異常時全体の寿命やデバイス喪失は未検証で、本番向けではありません。

このプログラムは試験用の実験経路で、既存アプリや DLL には組み込まれていません。認識処理は検出・OCR・行結合のフレーム結果を内部構造体にまとめ、コンソール表示と分離していますが、外部向けの結果 API はまだありません。同一クラス IoU 0.8 以上の重複除去後、テキスト検出閾値 0.25、アイコン閾値 0.8、OCR 閾値 0.7 で行を組み立て、従来の行末アイコン・右端とインデントの条件で結合し、各理由を表示します。低信頼 OCR も検出結果として出力しますが、行組立には含めません。複数フレーム間の行追跡や重複排除はなく、フレームごとの結果です。D3D12 デバイス・キュー、YOLO と OCR のセッションおよび前処理パイプラインはセッション内で再利用します。一方、共有テクスチャや YOLO の一時リソースはフレームごと、OCR の一時リソースは領域ごとに作成します。処理中に最新フレーム以外がスキップされ得るため、実時間処理を保証しません。画像と認識文字列にはプレイヤー名等が含まれ得ます。通常モードは検証用に画像・テンソルを読み戻し、両モードとも GPU 完了を CPU で待ちます。YOLO は CPU に1ノード、OCR は2ノードが割り当てられており、EP 内部転送は未測定です。GPU 間コピーがあり、モデル全体の GPU 完結やゼロコピーを意味しません。

### 本番の推論パイプラインの実測

`src\tests\inference_check.vcxproj` は、DLL に組み込んだ `src\ocr\inference.h` / `.cpp` をそのまま呼び、アダプタごとに 1 フレームの所要時間とゼロコピーの可否を測るコンソールです。OpenCV には依存しません。画像を D3D11 テクスチャに載せ、以降は本番と同じ経路（D3D12 共有 → 検出 → OCR → 行構築）を通します。

```powershell
$msbuild = "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
& $msbuild .\src\tests\inference_check.vcxproj /p:Configuration=Release /p:Platform=x64
.\x64\Release\inference_check\inference_check.exe --model-dir .\model --frames 120 --warmup 10
```

引数は `--image <png>`（既定 `sample\image.png`）、`--model-dir <dir>`（必須）、`--frames N`、`--warmup N`、`--adapter I`（省略時は全アダプタ。指定時は EP 探索もそのアダプタに限定）、`--cpu`（全体を CPU EP で実行）、`--cpu-ocr`（検出のみ GPU）、`--dump-text`（最終フレームの項目を表示）、`--json <path>`（結果を JSON で保存）です。目標は 30 FPS（33.33 ms）で、1 つでも下回ると終了コード 1 になります。

実行プロバイダーは既定で Windows ML のカタログから自動選択します（`src\ocr\ep_select.h`）。探索順はデバイスクラスごとに固定で、dGPU は `NvTensorRTRTXExecutionProvider` → `AMDGPUExecutionProvider` → `OpenVINOExecutionProvider` → `DmlExecutionProvider`、iGPU は `OpenVINOExecutionProvider` → `DmlExecutionProvider`、NPU は `OpenVINOExecutionProvider` → `VitisAIExecutionProvider` → `DmlExecutionProvider` です。却下した候補と理由は `rejected` に表示されます。

| 引数 | 既定 | 内容 |
|---|---|---|
| `--ep <名前\|auto>` | `auto` | 探索順を使わず、指定した EP だけを試す |
| `--ep-prepare` / `--no-ep-prepare` | 有効 | 導入済みで未登録のカタログ EP を登録する |
| `--ep-download` | 無効 | 未導入のカタログ EP を取得する。初回は数百 MB になる |
| `--ep-profile <shapes>` | 無し | 入力形状を固定して比較する診断用 |
| `--ocr-batch N` | 0（動的） | 認識のバッチを固定する。TensorRT-RTX 選択時は 17 が既定 |

`--dump-text` と `--cpu-ocr` を併用すると、DirectML のゼロコピー経路（入力だけを GPU に残す）と、CPU EP で同じ argmax モデルを実行した経路の文字列を突き合わせられます。実測では 62 項目の文字列が完全に一致し、信頼度だけが 4 件で 0.01〜0.02 ずれました（バッチサイズの違いによる DirectML のカーネル選択差）。

実測値は [OCR_DESIGN.md](OCR_DESIGN.md) の「本番の推論パイプライン」に記録しています。要点は、RTX 4070 Ti SUPER で TensorRT-RTX が 8.20 ms（122.0 FPS）、DirectML が 13.70 ms（73.0 FPS）、Intel 内蔵 GPU で OpenVINO が 216.65 ms（4.6 FPS）・DirectML が 175.33 ms（5.7 FPS）、CPU 実行で 616.41 ms（1.6 FPS）です。NVIDIA では TensorRT-RTX が選ばれ、前処理済みテンソルは CPU に読み戻しますが、argmax を畳み込んだ派生モデルでロジットの読み戻しを避けるため DirectML より速くなります。Intel 内蔵 GPU では探索順どおり OpenVINO が選ばれますが、実測では DirectML の方が速いという結果です。

TensorRT-RTX は入力形状を完全に固定しないと動きません（最適化プロファイルの範囲指定ではエンジン構築後の実行で落ちます）。`Config::ocr_batch` が 0 のときは TensorRT-RTX 選択時に 17 を自動適用し、切り出し数が足りない分はゼロで埋め、超える分はチャンクに分けます。派生モデル `model\PP-OCRv6_small_rec_argmax_fp16.onnx` は `python src\ocr\make_argmax_model.py` で再生成でき、元モデルと出力が一致することを検証します。この派生モデルは**全 EP 共通の既定**です（TensorRT-RTX、OpenVINO、CPU、DirectML すべて）。DirectML をキャプチャと同じアダプターで使うゼロコピーの場合も同じモデルを使い、入力テンソルだけを GPU に残して argmax 出力 1.1 KB を読み戻します。全ロジットを出す `PP-OCRv6_small_rec_fp16.onnx` は、`src\ocr\ocr_core.cpp` の検証ツールと派生元としてだけ残しています。

## 静止画像 OCR 検証

`src\ocr\ocr_sample.vcxproj` は既存 DLL と独立した x64 コンソールプロジェクトです。`src\ocr\ocr_core.h` の `ocr::Engine::Recognize` は 8-bit BGR `cv::Mat` を入力とするため、将来フレーム入力からも利用できます。現在は静止画像の det → 領域切り出し → rec のみで、行結合、フレーム追跡、キャプチャへの接続はありません。

### 準備・実行

- Visual Studio 2026 の C++ ワークロード、x64 の Windows ML NuGet 復元、および OpenCV 4.13.0 の x64 C++ 開発用ヘッダー・ライブラリ・DLL が必要です。参照プロジェクトで使用中の OpenCV ビルドを利用できます。画像の読み書きには Windows 標準 WIC を使用するため、OpenCV の PNG コーデックは不要です。
- OpenCV の install ディレクトリを `OpenCvDir` または環境変数 `OPENCV_DIR` に指定します。既定の配置は `include`、`x64\vc17\lib`、`x64\vc17\bin` です。既定のファイル名は Release が `opencv_world4130.lib`／`.dll`、Debug が `opencv_world4130d.lib`／`.dll` です。別名の場合は対応する構成の `OpenCvLibrary` と `OpenCvRuntime` を指定してください。各構成に対応する OpenCV バイナリが必要です。
- モデルと辞書は `model` の `PP-OCRv6_small_det.onnx`、`PP-OCRv6_small_rec.onnx`、`ppocrv6_dict.txt` を使用します。配布時はモデル・辞書・Windows ML・OpenCV のライセンスと必要な DLL を確認してください。

Visual Studio 開発者 PowerShell での例（OpenCV のパスは環境に合わせて変更）:

```powershell
msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="D:\opencv-4.13.0_build_for_wol2\install"
.\x64\Release\ocr_sample\ocr_sample.exe .\sample\image.png .\model .\x64\Release\ocr_sample\result.json .\x64\Release\ocr_sample\boxes.png
```

出力先が既に存在する場合は上書きします。入力画像・JSON・可視化画像には別々のパスを指定してください。JSON は UTF-8 で、元画像座標の四隅、検出信頼度、認識文字列・信頼度、処理時間を記録します。PNG 上の番号は JSON の `id` に対応します。出力にはキャラクター名等が含まれるため取り扱いに注意してください。空白を含むパスは引用符で囲みます。

モデルの公式設定に沿った BGR 正規化、DB 検出、CTC デコードを使用します。検出結果は行ではなく領域であり、分割・誤検出・誤認識があります。信頼度は正解確率ではありません。rec は横長画像の縦横比を維持し、幅 3200 を超える領域や検出候補が 3000 を超える場合は黙って切り捨てずエラーにします。閾値や精度は今後、正解データと比較して調整します。

### OCR テスト

```powershell
msbuild .\src\ocr\ocr_sample.vcxproj /p:Configuration=Release /p:Platform=x64 /p:OpenCvDir="D:\opencv-4.13.0_build_for_wol2\install" /p:OcrTestBuild=true
.\x64\Release\ocr_sample\ocr_core_tests.exe .\model --directml
python .\src\tests\ocr_sample_test.py
```

`--directml` はアプリ側で作成した D3D12 デバイス・キューを指定して `PP-OCRv6_small_rec_fp16.onnx` を実行し、描画文字の認識を CPU と比較します。RTX 4070 Ti SUPER では DirectML 246 ノード、CPU 2 ノードで文字列は一致しました。この OCR 単体テストの切り出し・前処理・入出力は CPU メモリを使用します。キャプチャとの試験用接続は上記の単発試験を参照してください。

最後のテストは通常の `ocr_sample.exe` を先にビルドし、配置済みモデル・画像を用意した状態で実行します。CTC とサンプルの一部を回帰確認しますが、画像全体の正解との精度評価ではありません。

### 行構築・追跡のテストとオフライン再生

`src\ocr\ocr_sample.vcxproj` は `OcrTestBuild` 以外にもビルドスイッチを持ちます。いずれも `OpenCvDir` の指定が必要です。

| スイッチ | 出力 | 内容 |
|---|---|---|
| `OcrModelIdsTestBuild` | `model_ids_tests.exe` | モデルの 11 クラスと `ItemKind` の対応、置換文字 |
| `OcrDetectionTrackerTestBuild` | `detection_tracker_tests.exe` | 検出の対応付け、スクロール量の推定 |
| `OcrLogPipelineTestBuild` | `log_pipeline_tests.exe` | 検出 → 追跡 → 行構築 → 送信の接続 |
| `OcrLogWorkerBuild` | `log_worker.exe` | 検出結果の JSONL を流し込むオフライン再生ワーカー |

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

`log_worker.exe` は推論を行いません。標準入力から次のテキストプロトコルを読み、1 行 1 JSON を標準出力へ返します。`D` 行の `text` は残り全部で、省略できます。

```
F <frame_id> <time_ms> <detection_available 0|1> <detection_count>
D <class_id> <x1> <y1> <x2> <y2> <confidence> <text_confidence> [text...]
Q
```

通常は `src\ocr\log_replay.py` 経由で使います。キャプチャツールが出力した JSONL を読み、フレームごとに 1 行ずつやり取りするためパイプが詰まりません。

```powershell
python .\src\ocr\log_replay.py --input <capture.jsonl> --output replay.jsonl
```

出力の先頭には `replay_metadata` 行が入り、入力パス、モデルの SHA-256、解像度、解決後のワーカー設定を記録します。`--line-height` などを省略した場合は最初のフレームから導出します。

### 送信単位の評価

`src\ocr\evaluate_sends.py` は、再生結果を正解と突き合わせて採点します。正解は送信単位の JSONL です。

```powershell
python .\src\ocr\evaluate_sends.py template --replay replay.jsonl --output truth.jsonl
# truth.jsonl を人手で直し、ヘッダの verified を true にする
python .\src\ocr\evaluate_sends.py evaluate --replay replay.jsonl --truth truth.jsonl
```

`template` はパイプライン自身の出力から雛形を作るため、そのままでは自分自身としか一致しません。人手で直す前提のものです。`evaluate` は件数、一致・欠落・余剰、完全一致率、平均文字誤り率（CER）、行数一致率、タイムスタンプ一致率、`uncertain` の一致率、ワースト 20 件を出します。`--max-cer` と `--min-exact` を指定すると、閾値を外れたときに終了コード 1 を返します。

## スモークテスト

`src\tests\capture_smoke.cpp` は `ffxiv_dx11.exe` という名前のテスト用ウィンドウを作り、列挙、開始、重複開始、画素色、停止、無効矩形、再開、破棄後の再作成を確認する手動の統合テストです。インタラクティブな Windows デスクトップと GPU が必要です。実際の FF14 の描画モード、DPI、HDR、複数 GPU、AMD／Intel の検証は別途必要です。
