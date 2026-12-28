# 実装状況と今後の計画

この文書は、いま何が動いていて、何を検討中で、どこが仮置きで、次に何をどの順で進めるかを 1 か所にまとめたものです。仕様は [dps_ocr_spec.md](dps_ocr_spec.md)、設計判断の背景と検証結果は [OCR_DESIGN.md](OCR_DESIGN.md)、ビルドと実行手順は [README.md](README.md) にあります。

最終更新: 2026-12-24

## 0. 文書の役割

| 文書 | 役割 | 書いてあること |
|------|------|----------------|
| [dps_ocr_spec.md](dps_ocr_spec.md) | 仕様（こうあるべき） | v1.0、v1.1、追加決定事項（2026-12-03 / 12-16 / 12-22） |
| [OCR_DESIGN.md](OCR_DESIGN.md) | 設計判断の背景 | 検証結果、実験記録、未確定の論点 |
| [README.md](README.md) | ビルドと実行 | 各 vcxproj のビルド方法、検証プログラムの引数 |
| 本文書 | 実装状況 | 実装済み / 検討中 / 構造 / 仮置き / 今後の順序 |

仕様と実装が食い違う場合は仕様を優先し、実装側を直します。仕様自体が未確定の箇所は「2.1 未解決」と「4. 仮置き」に集約しています。決定済みの論点は「2.2 解決済み」に残しています。

## 1. 実装済み

### 1.1 本番 DLL（`src/ff14dpsdll.vcxproj`）

| モジュール | ファイル | 内容 | 検証 |
|---|---|---|---|
| キャプチャ | `src/capture/capture.cpp`, `src/capture/capture_api.h` | Windows.Graphics.Capture でウィンドウ内の矩形を取得し、D3D11 テクスチャとして渡す。開始・停止・状態取得・フレーム取得 | `src/tests/capture_smoke.cpp` |
| C# クライアント | `src/csharp/Ff14Dps.Capture/CaptureClient.cs` | ウィンドウ列挙、開始・停止、FPS 設定、フレーム取得、ログ取得、OCR セッション | 手動 |
| フレームレート制限 | `src/capture/frame_rate_limiter.h` | 1〜240 FPS の目標上限、0 で無制限 | `src/tests/frame_rate_tests.cpp` |
| 推論パイプライン | `src/ocr/inference.h` / `.cpp` | キャプチャ → D3D12 共有 → YOLO 検出 → OCR 認識 → 行構築を 1 フレーム単位で実行。DirectML の GPU 割り当てを使い、前処理済みテンソルを GPU に置いたまま渡す。認識モデルは全 EP 共通で argmax を畳み込んだ派生モデルを使い、TensorRT-RTX ではさらにバッチを固定する。実行プロバイダーは Windows ML のカタログから探索する（`src/ocr/ep_select.h`） | `src/tests/inference_check.cpp` |
| ログキュー | `src/capture/log_queue.h` | 確定した 1 ログ行を保持する有限キュー（既定 4096 件）。あふれた件数を数え、黙って捨てない | `src/tests/log_queue_tests.cpp`（9 件） |
| ログ送信 API | `src/capture/capture.cpp`（`CapturePollLogs` / `CapturePushLogs`） | 確定したログ行をバッチで C# に渡す。`CaptureEnumerateWindows` と同じ 2 パス方式。あふれた件数は `CaptureStatus.logs_dropped` で返す | `src/tests/log_queue_tests.cpp` |
| OCR セッション API | `src/dll/ocr_session.cpp` | `CaptureCreateOcr` / `CaptureProcessFrame` / `CaptureFinishOcr` / `CaptureDestroyOcr`。キャプチャの最新フレームを奪わずに推論へ渡し、確定した行をログキューへ積む | 手動（`inference_check` で推論単体は検証済み） |

本番 DLL がエクスポートしているのはキャプチャ API と、その上に載るログ送信・OCR セッション API です。`src/ocr/inference.cpp` は `CaptureCreateOcr` から呼ばれます。パーサーは C# 側にあり、境界を越えるのは確定した 1 ログ行（`CaptureLogRecord`）だけです（[OCR_DESIGN.md](OCR_DESIGN.md) の「C++ DLL と C# の境界」）。

### 1.2 学習済みモデル（`model/`）

| モデル | ファイル | 内容 | 検証 |
|---|---|---|---|
| 検出（YOLO26n） | `model/best_fp16.onnx` | バトルログ用に学習済み。11 クラス（`text_segment`、各アイコン、`timestamp`）。float32 入力 `[1,3,640,640]`、float32 出力 `[1,300,6]`、重みに float16 を含む | CPU EP で 8 枚のサンプル画像の出力が有限であることを確認。DirectML で 426 ノードが GPU に割り当てられ、`src/tests/inference_check.cpp` で実測済み。正解データとの照合は未実施 |
| 検出（RF-DETR Small 512） | `model/rfdetr-small-512_fp16.onnx` | 比較用。512 固定入力 | Python 試作でのみ使用 |
| OCR 認識 | `model/PP-OCRv6_small_rec_argmax_fp16.onnx` | PP-OCRv6 の CTC 認識。末尾に `ArgMax` / `ReduceMax` を畳み込み、1 ステップあたりクラス番号と確率の 2 値だけを出す。本番 DLL はこれ 1 本だけを使う | `src/tests/inference_check.cpp` |
| OCR 認識（旧経路） | `model/PP-OCRv6_small_rec.onnx`, `model/PP-OCRv6_small_rec_fp16.onnx` | 全ロジットを出す元モデル。`src/ocr/ocr_core.cpp` の検証ツールと `make_argmax_model.py` の派生元だけが使う | `src/tests/ocr_core_tests.cpp` |
| OCR 検出 | `model/PP-OCRv6_small_det.onnx` | PP-OCRv6 の DB 検出 | `src/tests/ocr_core_tests.cpp` |
| 文字辞書 | `model/ppocrv6_dict.txt` | 認識の文字辞書 | 同上 |

YOLO の学習と本番 DLL への組み込みは完了しており、残っているのは精度の定量評価です。クラス ID は `dps_ocr_spec.md` の「YOLO モデルのクラス定義（2026-12-16）」を参照してください。

### 1.3 OCR・行構築コア

| モジュール | ファイル | 内容 | 検証 |
|---|---|---|---|
| OCR コア | `src/ocr/ocr_core.h` / `.cpp` | PP-OCRv6 の DB 検出と CTC 認識。`Engine`（検出＋認識）と `Recognizer`（認識のみ）。OpenCV に依存するため DLL には含めない | `src/tests/ocr_core_tests.cpp` |
| EP 選択（旧） | `src/ocr/ep_auto.h`, `src/ocr/ep_priority.h` | 実行プロバイダーの探索と優先順位。診断用で本番経路は使わない | `src/tests/ep_priority_tests.cpp`, `src/ocr/ep_probe.cpp` |
| EP 選択（本番） | `src/ocr/ep_select.h` | DXGI アダプターの列挙とデバイスクラス判定、Windows ML カタログ経由の EP 登録、dGPU／iGPU／NPU 別の探索順、候補ごとの却下理由の記録 | `src/tests/inference_check.cpp`（実機で探索順と却下理由を表示） |
| 行追跡（現行） | `src/ocr/line_tracker.h` / `.cpp` | 検出の対応付け、OCR 投票、スクロール量推定、行のグルーピング | `src/tests/line_tracker_tests.cpp` |
| トラッキング ID 状態（新） | `src/ocr/track_state.h` / `.cpp` | 最高信頼度の文字を保持、0.95 で確定、確定後も 5 フレーム毎に再 OCR 可否を返す | `src/tests/track_state_tests.cpp`（9 件） |
| 行 ID 状態（新） | `src/ocr/offline_rows.h` / `.cpp` | 行 ID、行信頼度、暫定／確定／送信済み、結合親行 ID、送信 ID、上端退出・1 秒アイドル・終端の送信判定 | `src/tests/offline_rows_tests.cpp`（23 件） |
| モデル ID 変換表（新） | `src/ocr/model_ids.h` | モデルの 11 クラスと `ItemKind` の 1:1 対応、置換文字、テキスト判定 | `src/tests/model_ids_tests.cpp`（7 件） |
| 検出トラッカー（新） | `src/ocr/detection_tracker.h` / `.cpp` | 検出の対応付けとトラッキング ID の付与、スクロール量の推定 | `src/tests/detection_tracker_tests.cpp`（15 件） |
| ログパイプライン（新） | `src/ocr/log_pipeline.h` / `.cpp` | 検出 → トラッカー → `track_state` → `offline_rows` の接続、幾何の導出、重複除去 | `src/tests/log_pipeline_tests.cpp`（15 件） |

`track_state` と `offline_rows` は 2026-12-22 の状態モデルをモデル非依存の状態機械として実装したものです。`log_pipeline` は検出結果を外から受け取る形で、推論そのものは呼びません。推論との接続は `src/ocr/inference.cpp` が担います（1.1 を参照）。

`detection_tracker` は `line_tracker` の置き換えです。`line_tracker` は行のグルーピングまで担いますが、新しい状態モデルは行の同一性をトラッキング ID で判定するため、検出単位の ID 付与だけを行う層を別に用意しました。

### 1.4 検証用プログラム（本番 DLL には含めない）

| プログラム | 内容 | 状態 |
|---|---|---|
| `src/tests/capture_gpu_interop.cpp` | キャプチャ → D3D12 共有 → GPU 前処理 | 80×60 / 40×60 / 79×59 で一致 |
| `src/tests/gpu_yolo_probe.cpp`, `src/tests/gpu_yolo_compare.py` | GPU 前処理と CPU 前処理の YOLO 入力比較 | 103/103 等一致。未対応クラス 5 の 1 件のみ差 |
| `src/tests/capture_yolo_ocr.h`, `src/tests/capture_yolo_ocr_test.py` | キャプチャ → DirectML YOLO → DirectML OCR | 26 / 28 / 35 領域一致 |
| `src/tests/yolo_rows.h`, `src/tests/yolo_rows_tests.cpp` | YOLO 検出結果から行を構築 | 通過 |
| `src/tests/gpu_submit_wait.h`, `src/tests/gpu_submit_wait_tests.cpp` | GPU 投入と待機の同期 | 通過 |
| `src/tests/log_queue_tests.cpp` | ログキューの容量・あふれ件数・古い順の取り出し | 通過（9 件） |
| `src/ocr/video_worker.cpp`, `src/ocr/video_ocr.py` | 動画のオフライン再生（baseline / tracked） | 動作 |
| `src/ocr/evaluate_video.py` | 追跡精度の評価（template / evaluate） | 動作 |
| `src/ocr/log_worker.cpp`, `src/ocr/log_replay.py` | 検出結果の JSONL を `log_pipeline` に流し込むオフライン再生（推論はしない） | 動作（60 fps の実キャプチャ 120 フレームで 0 拒否） |
| `src/ocr/evaluate_sends.py` | 送信単位の正解との比較（template / evaluate） | 動作 |
| `src/ocr/ep_probe.cpp`, `src/ocr/ep_smoke.py` | EP 探索とスモーク | RTX 4070 Ti SUPER で 45/45、59/59 |
| `src/ocr/make_argmax_model.py` | 認識モデルの末尾に ArgMax / ReduceMax を足した派生モデルを作り、元モデルと出力が一致することを検証する | 動作（バッチ 4 で完全一致） |
| `src/tests/inference_check.cpp` | アダプタごとに `src/ocr/inference` を回し、所要時間とゼロコピーの可否を測る | RTX 4070 Ti SUPER 122.0 FPS（TensorRT-RTX）、Intel Graphics 4.6 FPS（OpenVINO） |

### 1.5 Python 試作（`session-state/files/`、本番ではない）

| ファイル | 内容 |
|---|---|
| `video_tracking.py` | 状態機械の原型（暫定／確定、折り返しグループ、滞留・消失・上端退出） |
| `wrap_rules.py` | 折り返し結合規則の試作 |
| `sample_yolo_ocr.py`, `video_yolo_trial.py`, `video_yolo_report.py` | YOLO / RF-DETR のオフライン試験 |
| `replay_yolo_tracking.py`, `compare_timestamp_runs.py`, `make_timestamp_review.py` | 追跡の再現と比較、目視確認用の生成 |

これらは C++ の実装や DLL には接続していません。結果を集計の入力に使わないでください。

### 1.6 C# のログ処理（`src/csharp/`）

DLL が返す 1 ログ行を解釈し、DPS を集計する部分です。パーサーを C# に置く決定と、DLL との責務の分け方は [OCR_DESIGN.md](OCR_DESIGN.md) の「C++ DLL と C# の境界」を参照してください。入力は 2 系統あり、`LogRecordReader` が `log_worker` の書いた JSONL を、`NativeLogSource` が DLL の `CapturePollLogs` を読む。どちらも同じ `LogRecord` に揃います。

| 型 | ファイル | 内容 | 検証 |
|---|---|---|---|
| `LogRecord` | `src/csharp/Ff14Dps.LogProcessing/LogRecord.cs` | DLL が返す 1 ログ行。`send_id`、`text`、`damage_type`、`uncertain`、`notes` などをそのまま保持する | `LogRecordReaderTests` |
| `NativeLogRecord` | `src/csharp/Ff14Dps.LogProcessing/NativeLogRecord.cs` | `CaptureLogRecord` と 1 対 1 の P/Invoke 構造体（1488 バイト）。`ToLogRecord` / `FromLogRecord` で `LogRecord` と相互変換する | `NativeLogRecordTests`（7 件） |
| `LogRecordReader` | `src/csharp/Ff14Dps.LogProcessing/LogRecordReader.cs` | JSONL を読み、`frame` と `finish` の `logs` を取り出す。`replay_metadata` と壊れた行は読み飛ばす | `LogRecordReaderTests` |
| `CombatEvent` | `src/csharp/Ff14Dps.LogProcessing/CombatEvent.cs` | ダメージ、回復、バフの付与・終了、詠唱、敵視。`DamageType` は `damage_type` と一致する | `BattleLogParserTests` |
| `BattleLogParser` | `src/csharp/Ff14Dps.LogProcessing/BattleLogParser.cs` | 1 行を `CombatEvent` に変換する。`⇒` で結合された複数ログの分割、全角の正規化、`H P` などの OCR 誤りの吸収、結果のないアクション宣言の 5 秒間の保持を行う。解釈できない行は `LogLineKind.Unparsed` として数える | `BattleLogParserTests`、`SampleReplayTests` |
| `ActorIdentity` | `src/csharp/Ff14Dps.LogProcessing/ActorIdentity.cs` | 行為者を `名前@ワールド` で表す。`@` は最後の 1 つを区切りにし、前後に文字があるときだけワールドとして扱う。ワールド無しとワールド付きは別の鍵 | `ActorIdentityTests`（10 件） |
| `PetRegistry` | `src/csharp/Ff14Dps.LogProcessing/PetRegistry.cs` | ペット名と持ち主の対応。日本語クライアントの既定ペット 17 名を持つ。持ち主が分からないペットは登録だけして別行為者として残す | `PetRegistryTests`（9 件） |
| `DpsAggregator` | `src/csharp/Ff14Dps.LogProcessing/DpsAggregator.cs` | `ActorIdentity` ごとにダメージを合算し、`DpsSnapshot` を返す。ペットは持ち主に合算し、内訳を `ActorDps.PetDamage` に残す（`MergePets` で無効化できる）。`SnapshotWindow` で直近 N ミリ秒だけを集計できる | `DpsAggregatorTests`、`SampleReplayTests` |
| `Encounter` | `src/csharp/Ff14Dps.LogProcessing/Encounter.cs` | 1 戦闘の結果。開始・終了時刻、継続時間、合計ダメージ、`DpsSnapshot` | `EncounterTrackerTests` |
| `EncounterTracker` | `src/csharp/Ff14Dps.LogProcessing/EncounterTracker.cs` | 戦闘の開始・終了を判定する。`EncounterTrigger`（既定はダメージ・回復・敵視）で開始し、`IdleTimeoutMs`（既定 30 秒）の無通信で終了する。時間は外から与える | `EncounterTrackerTests`（14 件） |
| `CaptureClient` | `src/csharp/Ff14Dps.Capture/CaptureClient.cs` | DLL の P/Invoke ラッパー。ウィンドウ列挙、開始・停止、状態取得、`PollLogs` / `PushLogs`、`CreateOcr` | 手動 |
| `NativeLogSource` | `src/csharp/Ff14Dps.Capture/NativeLogSource.cs` | `CaptureClient` からログをバッチで引く薄いラッパー。`Poll` / `PollAll` / `Push` と、あふれた件数（`DroppedCount`）を公開する | 手動 |
| CLI | `src/csharp/Ff14Dps.Cli/Program.cs` | 録画した JSONL を読んで DPS と未解釈行を表示する。`--idle`、`--pet`、`--default-pets`、`--no-encounters` を持つ | 手動 |

実データ（`replay_5fps_limit50.jsonl`）では 314 レコードから 387 イベントを取り出し、未解釈は 14 行でした。未解釈の行はほぼすべて「行が途中で切れている」「OCR が崩壊している」ケースで、黙って捨てずに数えています。

## 2. 検討中

### 2.1 未解決

| 論点 | 現状の案 | 決めるために必要なもの |
|---|---|---|
| 検出・追跡アルゴリズム | `detection_tracker` を採用（2026-12-23 決定）。位置と幅で対応付け、署名は優先度として使う。`line_tracker` は行グルーピングまで担うため置き換え対象 | 実データでの ID 喪失率・誤結合率の比較 |
| 再 OCR の方針 | 5 フレーム毎に再 OCR し、高信頼度の結果のみ採用（2026-12-22 決定） | 実データでの精度と負荷の測定 |
| 候補の採用 | 最高信頼度の候補のみ保持。構文に合わせた数字の書き換えはしない | 誤認識の傾向 |
| 折り返しの判定 | 行末アイコン条件、右端 10% 条件 | 実データでの正解率 |
| `icon_pop` の扱い | 将来は除去。当面はデバッグ用に `[POP]` と表示 | パーサーでの要否 |
| `icon_arrow` / `icon_hq` の置換文字 | `⇒` / `[HQ]` | パーサー仕様の確定 |
| 検出器の選択 | YOLO26n と RF-DETR の比較 | 精度・速度の比較結果 |
| キャプチャの上書き方式 | 未取得フレームを上書きするため、追いつかないと行を復元できない | 見落としと遅延の実測 |

### 2.2 解決済み

| 論点 | 決定 | 残っている作業 |
|---|---|---|
| ゼロコピーの実現可否 | 2026-12-22 実測。キャプチャのテクスチャを D3D12 に共有し、検出・OCR の入力は GPU に置いたまま DirectML に渡せる。出力は検出が CPU（7 KB）、OCR はモデル内で argmax してから CPU（1.1 KB） | AMD での実測のみ残る |
| 実行プロバイダーの選択 | 2026-12-24 決定。Windows ML のカタログを主経路とし、デバイスクラスごとの探索順で最初に成立した EP を採用する。DirectML が最終フォールバック | 実機で利用可能な EP が増えたら探索順を見直す |
| TensorRT-RTX で認識モデルを使う条件 | 2026-12-22 実測。入力形状を完全に固定し（`Config::ocr_batch`）、argmax を畳み込んだ派生モデルでロジットを読み戻さないこと。両方を満たすと DirectML より 40% 速い。2026-12-24 に認識モデルを argmax 派生モデル 1 本に統一したため、前者の条件だけが残る | バッチ既定値はシーン依存 |
| C++ と C# の境界 | 2026-12-23 決定。境界を越えるのは確定した 1 ログ行のみで、最大でも 10 KB/秒程度。パーサーは C# に置き、DLL は折り返し結合とアイコン種別までを担う。`CapturePollLogs` のバッチ取得で渡す。実装は当初案の `const char*` ではなく、固定長の `CaptureLogRecord`（1488 バイト）を値でコピーする形にした。詳細は [OCR_DESIGN.md](OCR_DESIGN.md) の「C++ DLL と C# の境界」 | — |
| モデル ID と `ItemKind` の対応 | `src/ocr/model_ids.h` で 1:1 に対応させ、`ItemKind` の数値をモデルのクラス ID と一致させた | — |

## 3. 構造

### 3.1 全体構成

```
C++ DLL (ff14dpsdll)
  Windows.Graphics.Capture
    → GPU 前処理（切り出し・リサイズ・正規化）
    → YOLO26n 検出（text_segment / 各アイコン / timestamp）
    → トラッキング ID の対応付け（track_state）
    → PP-OCRv6 Rec（text_segment のみ）
    → 行構築・行追跡（offline_rows）
    → 折り返し結合・送信（RawLogRecord）
        │
        │ CapturePollLogs（有限キュー 4096 件、あふれ件数を返す）
        ▼
C# ログ処理ライブラリ
  パース → CombatEvent → ActorIdentity / PetRegistry → DPS 集計 → EncounterTracker
        │
        ▼
C# GUI (WinUI3)
```

### 3.2 モジュールの依存関係

```
capture.cpp ── capture_api.h ── CaptureClient.cs
frame_rate_limiter.h
log_queue.h ── capture.cpp ── ocr_session.cpp ── inference.h

ocr_core.h ──┬── line_tracker.h ── video_worker.cpp
             │
             └── ocr_sample.cpp
ep_auto.h / ep_priority.h ── ep_probe.cpp
ep_select.h ── inference.cpp

model_ids.h ──┐
track_state.h ─┼── log_pipeline.h ── log_worker.cpp ── log_replay.py
              │         │                              └── evaluate_sends.py
detection_tracker.h ─────┤
                         └── offline_rows.h

inference.h ── capture_api.h
     │
     └── log_pipeline.h ── inference_check.cpp
```

C# 側は `Ff14Dps.Capture`（`CaptureClient` / `NativeLogSource`）が DLL を呼び、`Ff14Dps.LogProcessing`（`LogRecord` → `BattleLogParser` → `CombatEvent` → `DpsAggregator` / `EncounterTracker`）が集計します。`Ff14Dps.Cli` は両方を参照します。

`log_pipeline` が検出結果を `detection_tracker` → `track_state` → `offline_rows` の順に流します。`line_tracker` は `video_worker` 専用で、本番経路からは外れます。`inference` がキャプチャのテクスチャから検出・OCR を実行し、その結果を `log_pipeline` に `FrameInput` として渡します。`log_pipeline` 自体は推論を呼ばないため、`log_worker` のように検出結果を外から与える経路でも同じ状態機械を使えます。

`ep_select` は `inference` 専用の実行プロバイダー選択層です。DXGI アダプターを列挙してデバイスクラス（dGPU／iGPU／NPU／CPU）を判定し、クラスごとの探索順に従って Windows ML のカタログから EP を登録します。DirectML だけが前処理済みテンソルを GPU に置いたまま渡せるため、キャプチャと同じアダプターの DirectML をゼロコピー経路として優先します。それ以外の EP は前処理済みテンソルを CPU に読み戻してから渡します。

### 3.3 状態機械の入出力

`log_pipeline` の 1 フレーム分の入力（`log::FrameInput`）。検出器の生の出力をそのまま渡します。

| 項目 | 内容 |
|---|---|
| `frame_id` | フレーム番号。単調増加が必要 |
| `time_ms` | キャプチャ時刻。減少不可 |
| `detection_available` | 検出に失敗したフレームでは `false`。状態を進めない |
| `detections` | `class_id`、`x1`、`y1`、`x2`、`y2`、`confidence`、`text`、`text_confidence` の並び |

`log_pipeline` はここから、クラス ID の検証、閾値による足切り、同一クラスの重複除去、`line_height` と `base_x` の導出、トラッキング ID の付与、`Item` への変換を行います。`line_height` と `base_x` を導出できるまでのフレームは捨てずに保持し、準備できた時点でまとめて流します。

`offline_rows` の 1 フレーム分の入力（`offline::FrameInput`）。行の区切りは呼び出し側が決め、`Item` の並びとして渡します。

| 項目 | 内容 |
|---|---|
| `frame_id` | フレーム番号。単調増加が必要 |
| `time_ms` | キャプチャ時刻。減少不可 |
| `detection_available` | 検出に失敗したフレームでは `false`。状態を進めない |
| `items` | 検出項目の並び。`Item` は `kind`、`box`、`text`、`confidence`、`ocr_ok`、`provisional_id`、`separator_before` を持つ |

行の判定に使う値は `Config` 側にあります（`line_height`、`window_width`、`base_x`、`indent_margin`、`viewport_top`、`exit_zone_lines` など）。

送信結果（`RawLogRecord`）:

| 項目 | 内容 |
|---|---|
| `send_id` | 送信 ID |
| `frame_id` | 送信したフレーム |
| `capture_time_ms` | 送信時のキャプチャ時刻 |
| `first_seen_ms` | 初回登録タイムスタンプ |
| `text` | 結合した文字列 |
| `has_timestamp` | 行に `timestamp` を含むか |
| `damage_type` | 攻撃アイコンの種類（1〜3）。判別できなければ -1 |
| `reason` | 送信理由（`ScrolledOff` / `Idle` / `Eof`） |
| `uncertain` | 不確実フラグ |
| `notes` | 警告・注記 |
| `row_ids` | 送信に含めた行 ID |
| `parent_row_id` | 親行 ID |
| `confidence` | 行信頼度 |
| `status` | 暫定 / 確定 / 送信済み |
| `session_id` | セッション ID |

`FrameReport` は `accepted`、`error`、`logs`、`untracked_rows`（ID のない行で送信しない件数）、`reappeared_sent`（送信済み行の再出現を抑止した件数）、`warnings` を返します。

## 4. 仮置き（暫定値）

実データで調整する前提の値です。仕様上の決定ではなく、実装の既定値です。

| 値 | 現在値 | 場所 | 決め方 |
|---|---|---|---|
| 確定信頼度 | 0.95 | `track_state::Config::commit_confidence`, `offline_rows::Config::commit_confidence` | 実データ。当初は経験的な暫定値 |
| 再 OCR 間隔 | 5 フレーム | `track_state::Config::reocr_interval_frames` | 実データ |
| 再 OCR 間隔（現行） | 信頼度 0.85 未満で 1 秒、以上で 3 秒 | `src/ocr/line_tracker.cpp` | 現状の設定を踏襲 |
| OCR 採用閾値 | 0.7 | `src/tests/capture_yolo_ocr.h` | 現状の設定を踏襲 |
| 上端退出ゾーン | 1.5 行 | `exit_zone_lines` | 実データ |
| 行 ID 一致率 | 0.5 | `id_match_ratio` | 実データ |
| 不確実とみなす信頼度 | 0.5 | `min_confidence` | 実データ |
| インデントの許容幅 | 4 px | `indent_margin` | 実データ |
| 折り返しとみなす最大インデント | 12 px | `offline_rows::Config::max_indent` | 実データ |
| アイドル送信 | 1000 ms | `idle_send_ms` | 実データ |
| 新規 ID の持続 | 2 フレーム | `new_id_persist_frames` | 実データ |
| 同一結果の確定回数 | 3 回 | `commit_observations` | 実データ |
| 送信済み行の保持 | 60000 ms | `committed_retention_ms` | メモリ使用量 |
| 退出猶予 | 2 フレーム | `exit_grace_frames` | 実データ |
| OCR の切り出し余白 | 1 px | `PrepareRecognitionInput` | 実データ |
| 検出信頼度 | 0.25 | `src/tests/capture_yolo_ocr.h` | 実データ |
| アイコン信頼度 | 0.8 | `src/tests/capture_yolo_ocr.h` | 実データ |
| 重複抑制の IoU | 0.8 | `src/tests/yolo_rows.h` | 実データ |
| 折り返しの右端条件 | 右端 10% | Python 試作 | 実データ |
| 追跡の不確実判定 | 0.25 秒 | `src/ocr/line_tracker.cpp`, `src/ocr/video_ocr.py` | 実データ |
| 画素変化の再 OCR 判定 | 0.02 | `src/ocr/line_tracker.cpp` | 実データ |
| 追跡の水平重なり率 | 0.8 | `detection_tracker::Config::min_x_overlap` | 実データ |
| 追跡の幅の比の許容 | 0.35 | `detection_tracker::Config::max_width_ratio` | 実データ |
| 追跡のスクロール探索窓 | 4 行 | `detection_tracker::Config::max_scroll_lines` | 実データ |
| 追跡の位置ずれ許容 | 5 px | `detection_tracker::Config::scroll_tolerance` | 実データ |
| 追跡の水平ずれ許容 | 10 px | `detection_tracker::Config::max_x_shift` | 実データ |
| 追跡の欠落許容 | 2 フレーム | `detection_tracker::Config::max_missing_frames` | 実データ |
| 署名に使う OCR 信頼度 | 0.9 | `log::Config::signature_confidence` | 実データ |
| 幾何の導出フレーム数 | 5 | `log::Config::geometry_frames` | 実データ |
| トラックの保持 | 30 フレーム | `log::Config::track_max_age_frames` | 実データ |
| 検出の入力サイズ | 640×640 | `inference::kDetectorInputWidth` / `kDetectorInputHeight` | モデルの固定入力 |
| OCR の入力幅 | 320 固定 | `src/ocr/inference.cpp` の `OcrPreprocessor::kInputWidth`（内部） | モデルの学習時幅。可変にすると DirectML が毎回グラフを再計画するため固定する |
| OCR のバッチ上限 | 64 切り出し | `src/ocr/inference.cpp` の `OcrPreprocessor::EnsureCapacity`（内部） | メモリ使用量 |
| EP の探索順 | dGPU: NvTensorRT-RTX → AMDGPU → OpenVINO → DirectML／iGPU: OpenVINO → DirectML／NPU: OpenVINO → VitisAI → DirectML | `src/ocr/ep_select.h` の `BuildCandidates` | 実機で利用可能な EP が増えたら見直す |
| カタログ EP の登録 | 導入済みなら登録する（`ep_prepare`） | `inference::Config::ep_prepare` | 登録は安価なので既定で有効 |
| カタログ EP の取得 | 未導入なら取得しない（`ep_download`） | `inference::Config::ep_download` | 初回取得が数百 MB になるため既定で無効 |
| GUI のスナップショット間隔 | 100〜250 ms | 未実装 | 実装時に実測 |

## 5. 今後の実装内容と順番

依存関係の順に並べています。学習済みモデル（`model/best_fp16.onnx`）は既にあるため、Phase 0 と 1 は GPU がなくても進められます。

現時点の状態: **Phase 0〜6 は実装済み**（Phase 0 は正解データの人手修正、Phase 1 は実データでの精度改善、Phase 2 は AMD での実測、Phase 5 は手計算との照合、Phase 6 は実キャプチャでの確認が残り）、**Phase 7 は未着手**です。次に着手するのは Phase 7（異常系と長時間の検証）です。

| Phase | 内容 | 状態 |
|---|---|---|
| 0 | 正解データと定量評価の基盤 | 評価スクリプト実装済み。正解データの人手修正が残り |
| 1 | モデル ID の変換と状態機械の接続 | 実装済み。実データでの精度改善が残り |
| 2 | YOLO / ONNX の本番パイプライン | 実装済み。AMD での実測が残り |
| 3 | DLL → C# の送信 API | 実装済み |
| 4 | C# のパーサーと CombatEvent | 実装済み。`PartyFilter` は未着手 |
| 5 | DPS 集計 | 実装済み。手計算との照合が残り |
| 6 | WinUI3 GUI | 実装済み。実キャプチャでの確認が残り |
| 7 | 異常系と長時間の検証 | 未着手 |

### Phase 0: 正解データと定量評価の基盤

- 目的: 以降の判断を実測で行えるようにする。
- 内容: 学習用のアノテーションは完了しているため、ここでは評価用の正解（フレームと正解行）を用意する。文字・数値の認識精度、二重計上・見落とし・誤結合、未解析数の指標を定義する。プライバシーに配慮してフレームと正解を管理する。
- 完了条件: 同一データで 2 つの実装を比較できる評価スクリプトが動く。
- 状態: **評価スクリプトは実装済み**（`src/ocr/evaluate_sends.py`）。送信単位で、件数・完全一致率・文字誤り率（CER）・行数一致率・タイムスタンプ一致率・`uncertain` の一致率を出す。`template` で正解の雛形を作り、`evaluate` で採点する。
- 残り: **正解データの人手修正**。雛形はパイプライン自身の出力なので、そのままでは自分自身としか一致しない。

### Phase 1: モデル ID の変換と状態機械の接続

- 目的: 2026-12-22 の状態モデルを実際の検出結果で動かす。
- 内容: モデル ID → `ItemKind` の明示的な変換表を作る。検出結果を `FrameInput` に変換し、`track_state` と `offline_rows` を呼ぶ。`icon_pop` の扱いと `icon_arrow` / `icon_hq` の置換文字を確定する。
- 完了条件: 動画を入力して `RawLogRecord` が出力され、暫定／確定／送信済みの遷移が目視で確認できる。
- 状態: **実装済み**。`src/ocr/model_ids.h`（11 クラスの 1:1 変換）、`src/ocr/detection_tracker.h` / `.cpp`（トラッキング ID の付与）、`src/ocr/log_pipeline.h` / `.cpp`（接続）、`src/ocr/log_worker.cpp` と `src/ocr/log_replay.py`（オフライン再生）を追加。実キャプチャ 120 フレームで `RawLogRecord` が出力されることを確認済み。当初は `line_tracker` から呼ぶ想定だったが、新しい状態モデルは行の同一性をトラッキング ID で判定するため、検出単位の ID 付与を行う `detection_tracker` を別に用意し、`log_pipeline` が両者を接続する形にした。
- 残り: 実キャプチャでの精度改善。現状の実測値は次のとおり。

| 指標 | 実測値（60 fps・120 フレーム） |
|---|---|
| 送信数 | 51 |
| 1 送信あたりの行数 | 1 行 26、2 行 14、3 行 5、4 行 4、5 行 1、11 行 1 |
| トラッキング ID の入れ替わり | 5.7%（修正前 9.3%） |
| `duplicate_provisional_id` | 6 件（修正前 26 件） |
| `row_id_changed` | 25 件（修正前 39 件） |
| `indent_unknown` | 11 件 |
| `ambiguous_wrap` | 9 件 |

既知の制限:

- 連続する `⇒` 行は、別のログの先頭でも折り返しと見なして連結する。幾何だけでは区別できず、`ambiguous_wrap` と `uncertain` を付けて下流に知らせる。
- 行頭のテキストが検出から漏れると、その行は新しいログか折り返しかを判定できない。`indent_unknown` を付けて単独行として扱う（誤って 2 つのログを連結するより安全なため）。
- 5 fps 相当の早送りでは 1 フレームのスクロールが 3〜16 行に達し、追跡が成立しない。実運用の 30〜45 fps を前提とする。

### Phase 2: YOLO / ONNX の本番パイプライン

- 目的: 検出と OCR を DLL 内で連続実行する。
- 内容: 学習済みの `model/best_fp16.onnx` を DLL に組み込み、GPU 前処理から検出・OCR までを接続する。Windows ML の EP 探索と GPU 間の受け渡し・同期・コピーの有無を NVIDIA / AMD / Intel で検証する。
- 完了条件: 実機で 30 FPS 相当の処理が回り、ゼロコピーの可否が GPU ごとに記録されている。
- 状態: **実装済み**。`src/ocr/inference.h` / `.cpp` を追加し、`src/tests/inference_check.cpp` で実測した。

実行プロバイダーは `src/ocr/ep_select.h` が Windows ML のカタログから選びます。探索順はデバイスクラスごとに固定です。

| デバイスクラス | 探索順 |
|---|---|
| dGPU | `NvTensorRTRTXExecutionProvider` → `AMDGPUExecutionProvider` → `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| iGPU | `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| NPU | `OpenVINOExecutionProvider` → `VitisAIExecutionProvider` → `DmlExecutionProvider` |
| CPU | `CPUExecutionProvider` |

各候補は「2 つのセッションを作り、実際にノードがその EP に割り当てられたか」で採否を決めます。却下した候補と理由は `src/tests/inference_check.cpp` が表示します。実測機（RTX 4070 Ti SUPER + Intel Graphics）での結果は次のとおりです。

| 候補 | 結果 |
|---|---|
| dGPU `NvTensorRTRTXExecutionProvider` | **採用**（2026-12-22 実測）。検出 427 ノード、認識 248 ノードがすべて TensorRT に載る |
| dGPU `AMDGPUExecutionProvider` | 却下。カタログに無い |
| dGPU `OpenVINOExecutionProvider` | 却下。`no matching device`（OpenVINO から dGPU が見えない） |
| dGPU `DmlExecutionProvider` | 次点。TensorRT-RTX が使えない環境では採用される |
| iGPU `OpenVINOExecutionProvider` | **採用**（2026-12-22 実測）。検出 427 ノード、認識 250 ノードがすべて OpenVINO に載る |
| iGPU `DmlExecutionProvider` | 次点。OpenVINO が使えない環境では採用される |

探索順はデバイスクラス単位なので、dGPU と iGPU の両方がある機体ではキャプチャが iGPU でも dGPU の系統が先に試されます。`Config::ep_adapter_only`（`src/tests/inference_check.cpp` の `--adapter` 指定時に自動で有効）を立てると、指定アダプタの候補だけに絞って単体で測れます。

カタログ EP の扱いは 2 段階です。導入済みで未登録のものは既定で登録し（`Config::ep_prepare`）、未導入のものは既定では取得しません（`Config::ep_download`）。初回取得が数百 MB になるためです。

| 項目 | RTX 4070 Ti SUPER（TensorRT-RTX） | RTX 4070 Ti SUPER（DirectML） | Intel Graphics（OpenVINO） | Intel Graphics（DirectML） |
|---|---|---|---|---|
| 実行プロバイダー | TensorRT-RTX（検出 427 / OCR 250 ノード） | DirectML（検出 426 / OCR 248 ノード） | OpenVINO（検出 427 / OCR 250 ノード） | DirectML（検出 426 / OCR 248 ノード） |
| キャプチャ → D3D12 | 共有（CPU コピーなし） | 共有（CPU コピーなし） | 共有（CPU コピーなし） | 共有（CPU コピーなし） |
| 検出・OCR の入力 | GPU | GPU | GPU | GPU |
| 検出・OCR の出力 | CPU（検出 7 KB、OCR はモデル内で argmax 後に 1.1 KB） | CPU（検出 7 KB、OCR はモデル内で argmax 後に 1.1 KB） | CPU（検出 7 KB、OCR はモデル内で argmax 後に 1.1 KB） | CPU（検出 7 KB、OCR はモデル内で argmax 後に 1.1 KB） |
| ゼロコピー | 不可（前処理済みテンソルを CPU に読み戻す） | 可（入力のみ。出力は 1.1 KB を読み戻す） | 不可 | 可（入力のみ。出力は 1.1 KB を読み戻す） |
| 1 フレームの平均 | **8.20 ms（122.0 FPS）** | 13.70 ms（73.0 FPS） | 216.65 ms（4.6 FPS） | 175.33 ms（5.7 FPS） |
| 内訳（ブリッジ / 前処理 / 検出 / OCR / 行） | 0.09 / 0.26 / 3.17 / 4.44 / 0.10 ms | 0.09 / 0.26 / 2.84 / 10.42 / 0.10 ms | 0.21 / 0.57 / 47.15 / 168.62 / 0.11 ms | 0.19 / 0.98 / 41.33 / 133.38 / 0.11 ms |
| CPU 実行（参考） | 373.11 ms（2.7 FPS） | 616.41 ms（1.6 FPS） | — | — |

実行間のばらつきは数 % 程度です（同じ条件の別実行で DirectML は 13.66〜14.60 ms / 68.5〜73.2 FPS、TensorRT-RTX は 8.16〜8.99 ms / 111〜122 FPS、Intel は 175.33〜176.46 ms / 5.7 FPS）。

2026-12-24 に認識モデルを argmax 派生モデル 1 本に統一した後の再測（20 フレーム、ウォームアップ 5）では、RTX 4070 Ti SUPER で TensorRT-RTX 8.59 ms（116.4 FPS、OCR 4.72 ms）、DirectML 11.75 ms（85.1 FPS、OCR 8.29 ms）でした。DirectML のゼロコピー経路は入力テンソルだけを GPU に残し、argmax 出力 1.1 KB を読み戻します。

Intel 内蔵 GPU では探索順どおり OpenVINO が採用されますが、実測では DirectML の方が 1.2 倍速い（216.65 ms 対 175.33 ms）結果でした。OpenVINO はゼロコピー不可で前処理済みテンソルを読み戻すため、その分が上乗せされています。探索順は仕様どおり OpenVINO 先頭のままにしていますが、内蔵 GPU の実用性を優先するなら DirectML を先頭にする判断余地があります。

参考として、`OpenVINOExecutionProvider` を明示指定した場合は NVIDIA 上で 231.82 ms（4.3 FPS）でした。前処理済みテンソルを CPU に読み戻す経路になり、DirectML のゼロコピーより遅くなります。文字列は DirectML と完全に一致し、信頼度だけが 0.01〜0.02 ずれます。

性能を決めた要因は 4 つで、いずれも実測で切り分けたものです。

1. **OCR の入力幅を 1 種類に固定する。** DirectML は直近の入力形状しか保持しないため、切り出しごとに幅が変わると毎回グラフを再計画します（1 形状あたり約 80 ms）。幅を 320 に固定しただけで 780 ms → 128 ms になりました。
2. **切り出しを 1 回のバッチにまとめる。** 認識モデルのバッチ次元は動的なので、34 個の切り出しを 1 回で流せます。128 ms → 96 ms。
3. **CTC の argmax をモデルに畳み込む。** 認識の出力は 1 切り出しあたり 40×18710 の float（3 MB）、34 個で 101 MB あり、CPU への読み戻しだけで 96 ms かかっていました。当初は DirectML のゼロコピー経路だけコンピュートシェーダで最良クラスを求めていましたが、2026-12-24 に `src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した派生モデル 1 本に統一しました。出力は `[N, steps]` の 2 テンソル（バッチ 17 で 1.1 KB）になり、96 ms → 11 ms（DirectML）、51.36 ms → 4.46 ms（TensorRT-RTX）。
4. **TensorRT-RTX 用にバッチを固定する。** 下記「TensorRT-RTX を使うための条件」を参照。

#### TensorRT-RTX を使うための条件

**条件 1: 入力形状は完全に固定でなければならない。** TensorRT-RTX は最適化プロファイルの min/opt/max 範囲を受け付けず、1 つの静的形状に対してのみエンジンを構築します。範囲を渡すとエンジン構築自体は成功し（248 ノード）、実行時に `Static dimension mismatch ... Expected dimensions are [32,3,48,320]` で落ちます。そこで `Config::ocr_batch` を導入し、TensorRT-RTX が選ばれたときだけ `x:<N>x3x48x320` の静的形状を宣言します。切り出し数が N に満たない場合は `OcrPreprocessor::Blank()`（`resized_width = 0` でシェーダがゼロを書く）で埋め、N を超える場合は N 個ずつのチャンクに分けて余りを次チャンクで処理します。DirectML は動的バッチのままの方が速い（固定 32 にすると OCR が 10.5 ms → 20.1 ms）ため、この固定は TensorRT-RTX のときだけ適用します。

バッチ数は TensorRT のカーネル選択に依存し、1 切り出しあたりのコストはバッチ数に対して単調ではありません。62 切り出しのフレームでの実測は次のとおりです。

| バッチ | 12 | 15 | 16 | **17** | 18 | 20 | 24 | 32 |
|---|---|---|---|---|---|---|---|---|
| OCR 平均 | 5.07 ms | 6.40 ms | 6.23 ms | **4.44 ms** | 4.66 ms | 4.94 ms | 5.72 ms | 8.09 ms |

既定値は実測最良の 17（`kTensorRtOcrBatch`）で、`--ocr-batch` / `Config::ocr_batch` で上書きできます。

**条件 2: ロジットを CPU に読み戻さない。** 認識の出力は `[N, steps, 18710]` の float で、バッチ 32 では 95.8 MB あります。実測の実効帯域 2.5 GB/s では読み戻しだけで 43 ms かかっていました（これが TensorRT-RTX が 51 ms だった原因です）。そこで `src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した `model/PP-OCRv6_small_rec_argmax_fp16.onnx` を用意しました。出力は `[N, steps]` の 2 テンソル（バッチ 17 で 1.1 KB）になり、OCR は 51.36 ms → 4.46 ms になりました。2026-12-24 にこの派生モデルを全 EP の既定にしたため、条件 2 は「満たすかどうか」ではなく「常に満たされている」状態です。DirectML でも argmax モデルの出力は logits モデルの `argmax(axis=2)` と完全に一致することを確認しています（バッチ 1 / 4 / 17 で index・value とも完全一致）。

DirectML と TensorRT-RTX の間では 62 行中 10 行が異なりますが、内訳は信頼度の 0.01〜0.02 の差と 1 文字（`ドシスIII` / `ドシスII`）で、fp16 カーネルの丸め方の違いによるものです。同じ EP を 2 回実行した場合は 62 行すべて一致するため、追跡・結合の状態機械は決定的です。

既知の制限:

- Intel の内蔵 GPU では OpenVINO で 4.6 FPS、DirectML で 5.7 FPS と、どちらも 30 FPS に届きません。検出と OCR の両方が GPU 性能に比例して遅く、CPU 実行（1.6 FPS）よりは速いものの実用水準ではありません。
- Intel 内蔵 GPU の探索順は仕様どおり OpenVINO 先頭ですが、実測では DirectML の方が速い。順序の見直しは未判断。
- AMD の GPU では未実測です。`AMDGPUExecutionProvider` はカタログに無いため、AMD 機では DirectML が使われます。
- TensorRT-RTX のバッチ既定値 17 は 1 つのシーン（62 切り出し）での実測値です。切り出し数が大きく変わるシーンでは `--ocr-batch` で再調整する余地があります。
- 毎フレーム全切り出しを OCR します。`track_state` の再 OCR 間隔（5 フレーム）を使う最適化は未適用で、必要になったときの余地として残しています。
- 検出の出力は CPU に読み戻します（300×6 の float で 7 KB）。ここは削る必要がないため GPU に留めていません。

### Phase 3: DLL → C# の送信 API

- 目的: C# 側が行結果を受け取れるようにする。
- 内容: `CapturePollLogs` を追加する。`CaptureEnumerateWindows` と同じ 2 パス方式（`capacity` 0 で必要数を返す）とし、文字列は UTF-8 のまま DLL が所有する。文字コード、長さ、メモリ所有権、スレッド、停止時の寿命、バージョン互換性を定義する。
- 内容: キューは有限（例: 4096 件）とし、欠落を黙って隠さない。フレームは上書きしてよいが、ログは数値の合算に使うため、あふれた件数を `CaptureStatus` で返して C# 側に集計が不完全な可能性を通知する。
- 完了条件: C# から `RawLogRecord` 相当のバッチを取得でき、欠落件数も取得できる。
- 現状: 実装済み。`src/capture/log_queue.h` の有限キュー（既定 4096 件）に確定行を積み、`CapturePollLogs` でバッチ取得する。あふれた件数は `CaptureStatus.logs_dropped` で返す。C# 側は `Ff14Dps.Capture` の `CaptureClient.PollLogs` と `NativeLogSource` が担う。`CaptureCreateOcr` 系の API で推論とキューを接続済み。

### Phase 4: C# のパーサーと CombatEvent

- 目的: 行文字列を構造化イベントにする。
- 内容: ログ種別ごとの解析ルール、未解析行の保持、継続ダメージ・主語省略・ペット・同名の扱い。仕様書内のパーサー例は参考案であり、実ログで検証する。
- 完了条件: 実ログに対して未解析率と誤解析が測定されている。
- 現状: `src/csharp/Ff14Dps.LogProcessing` の `BattleLogParser` として実装済み。録画した JSONL に対して未解析率を測定できる。ペットの統合は `PetRegistry`、同名の別人の区別は `ActorIdentity` で対応済み。DLL の `CapturePollLogs` とも `NativeLogSource` で接続済み。

### Phase 5: DPS 集計

- 目的: 戦闘単位の集計を出す。
- 内容: 戦闘開始・終了の判定、戦闘全体 DPS と直近 N 秒 DPS、分母の時間の定義。キャプチャ時刻がログの発生時刻ではないことを考慮する。
- 完了条件: 既知の戦闘で手計算と一致する。
- 現状: `DpsAggregator` で `ActorIdentity` ごとに合算し、`SnapshotWindow` で直近 N 秒を出せる。戦闘の開始・終了は `EncounterTracker` で判定する（既定はダメージ・回復・敵視で開始し、30 秒の無通信で終了）。手計算との照合は未実施。

### Phase 6: WinUI3 GUI

- 目的: 表示と領域選択。
- 内容: DPS メーター表示、領域選択オーバーレイ、バックグラウンド処理と UI スレッドの分離、100〜250 ms ごとのスナップショット反映。
- 完了条件: 実機で表示が破綻せず、集計が不完全な場合にその旨が分かる。
- 状態: **実装済み**。`src\csharp\DaitaiMeter`（WinUI3 アプリ）、`src\csharp\DaitaiMeter.Core`（UI 非依存の名寄せ・行生成・設定・クールダウン）、`src\csharp\DaitaiMeter.Core.Tests`（MSTest）を追加した。DPS 画面は `ItemsRepeater` + `ProgressBar` で 1 位を 100% とした割合を出し、既定ではパーティ平均と登録者の 2 行だけを表示する。「詳細」で他のメンバーを DPS 順に開き、`ItemCollectionTransitionProvider` で並べ替えをアニメーションする。名前は既定で `Player A`、`Player B` … と取得順に割り当て、登録名とはレーベンシュタイン距離 90% 以上で名寄せする。設定は `%LOCALAPPDATA%\DaitaiMeter\settings.json` に保存し、キャプチャ範囲・FPS（既定 30）・表示名（24 時間のクールダウン付き）・常に手前を次回起動時に読み込む。推論モデルと辞書はリポジトリの `model` から出力の `model` へ自動コピーし、アプリは実行ファイルの隣を探すためモデルの場所設定は持たない。DLL を使わないデモ表示で動作を確認済み（デモの強さは乱数で決まり、数秒ごとに引き直すので順位は固定ではない）。
- 領域選択: `src\csharp\DaitaiMeter\Services\RegionPicker.cs` でドラッグと 2 点クリックの両方を実装した。入力用の窓は `LWA_ALPHA` を 1 にしてほぼ見えなくし、選択枠の窓は `LWA_COLORKEY` でマゼンタを抜く 2 枚構成。1 枚で色キーを使うと抜いた部分がクリックも透過してマウスを受けられないため。ドラッグ・2 点クリック・Esc・右クリックの 4 経路を自動操作で確認済み。
- GPU: 検出・OCR を GPU で行うかのチェックボックスは廃止し、起動時に `CaptureProbeOcr` / `CaptureWarmUpOcr` で Windows ML を調べて `ep_select` の優先順に任せる。結果は設定画面に表示し、「もう一度調べる」で再実行できる。キャプチャ範囲が未定のときはエンジンの準備を「計測開始」まで遅らせる。
- 常に手前: 設定画面のチェックボックスに加えて、DPS 画面にも「最前面」トグルを置いた。
- パッケージ: `PackageBuild=true` で MSIX を作れる（`Package.appxmanifest`、`Assets\*.png`、`AddNativeDllToAppxPayload`）。ストア提出前の残件は README の「MSIX パッケージを作る」に列挙した。
- 残り: **実キャプチャでの確認**。領域選択は FF14 の実ウィンドウでは未確認（自動操作では DaitaiMeter のウィンドウ上で確認）。

### Phase 7: 異常系と長時間の検証

- 目的: 実運用での破綻を潰す。
- 内容: 同文連続、急速スクロール、OCR の数字誤認識、行の欠落・誤結合、低信頼、ウィンドウのリサイズ・終了、処理遅延、キューあふれ、長時間の滞留。
- 完了条件: 各項目に再現手順と結果が記録されている。
- 状態: **未着手**。キューあふれは `CaptureStatus.logs_dropped`、未解釈行は `LogLineKind.Unparsed` で件数を取れるため、計測の入口だけはできている。

### 既存の推奨実装順序との対応

`dps_ocr_spec.md` には推奨実装順序が 2 つあります。v1.0 は「12. 推奨実装順序」の 8 項目、v1.1 は「23. 推奨実装順序」の 19 項目です。以下は両方を本文書の Phase に対応させ、現時点の状態を付けたものです。

v1.0 の 8 項目:

| 既存の項目 | 本文書の Phase | 状態 |
|---|---|---|
| 1. C++ Engine 基盤（領域キャプチャ） | — | 実装済み |
| 2. 学習データ作成（アノテーション＋YOLO 学習） | — | 実装済み（`model/best_fp16.onnx`） |
| 3. 検出・追跡（YOLO 推論＋TextTrack） | Phase 1・2 | 実装済み |
| 4. 行構築・結合（Row Build → RowTrack → Bottom Hold → 折り返し → RawLog） | Phase 1 | 実装済み |
| 5. DLL 連携（DLL 化＋P/Invoke） | Phase 3 | 実装済み（`CapturePollLogs` / `CaptureClient`） |
| 6. C# ロジック（正規化 → CombatEvent → ペット → PartyFilter → DPS） | Phase 4・5 | 実装済み（`PartyFilter` のみ未着手） |
| 7. UI 実装（WinUI3） | Phase 6 | 実装済み（`src\csharp\DaitaiMeter`） |
| 8. 検証基盤（ダンプ＋オフライン再生） | Phase 0・7 | Phase 0 は実装済み、Phase 7 は未着手 |

v1.1 の 19 項目:

| 既存の項目 | 本文書の Phase | 状態 |
|---|---|---|
| 1. キャプチャ | — | 実装済み |
| 2. アノテーション作成 | — | 実装済み |
| 3. YOLO 学習 | — | 実装済み（`model/best_fp16.onnx`） |
| 4. Detection 確認 | Phase 2 | 実装済み（`src/tests/inference_check.cpp`） |
| 5. TextTrack 実装 | Phase 1 | 実装済み（`src/ocr/detection_tracker`） |
| 6. OCR 実装 | Phase 2 | 実装済み（`src/ocr/inference`） |
| 7. OCR 投票実装 | Phase 1 | 実装済み（`track_state` の信頼度更新） |
| 8. Row Build 実装 | Phase 1 | 実装済み（`src/ocr/offline_rows`） |
| 9. RowTrack 実装 | Phase 1 | 実装済み（`src/ocr/offline_rows`） |
| 10. 差分抽出実装 | Phase 1 | 実装済み（`src/ocr/log_pipeline` の新規行検出） |
| 11. 最下行保留実装 | Phase 1 | 実装済み（`track_state` の滞留・上端退出・1 秒停止） |
| 12. 折り返し結合実装 | Phase 1 | 実装済み（`offline_rows` の結合親行） |
| 13. RawLog 実装 | Phase 1 | 実装済み（`RawLogRecord`） |
| 14. CombatEvent パーサー実装 | Phase 4 | 実装済み（`src/csharp/Ff14Dps.LogProcessing/BattleLogParser.cs`） |
| 15. PartyFilter 実装 | Phase 4 | 未着手 |
| 16. DPS 集計実装 | Phase 5 | 実装済み（`DpsAggregator` / `EncounterTracker`） |
| 17. WinUI3 表示実装 | Phase 6 | 実装済み（`src\csharp\DaitaiMeter`） |
| 18. ダンプ機能実装 | Phase 0・7 | `--dump-text` / `--json` のみ実装済み、Phase 7 は未着手 |
| 19. オフライン再生モード実装 | Phase 0 | 実装済み（`src/ocr/log_replay.py`） |

元の順序表に存在せず、Phase 2 で追加した作業:

| 追加した作業 | 追加理由 | 状態 |
|---|---|---|
| Windows ML カタログ経由の EP 選択（`src/ocr/ep_select.h`） | 元の順序表は「DirectML で動かす」前提で、EP の探索順が無かった | 実装済み |
| TensorRT-RTX 向けの静的形状対応（`Config::ocr_batch`、ゼロ埋め・チャンク分割） | TensorRT-RTX は最適化プロファイルの範囲を受け付けず、動的バッチでは実行できない | 実装済み |
| argmax 畳み込み派生モデル（`src/ocr/make_argmax_model.py`） | ロジットの読み戻しが支配的コストになる。2026-12-24 に全 EP の既定に統一し、GPU 側の argmax シェーダは廃止した | 実装済み |
| アダプタ固定の測定（`Config::ep_adapter_only`） | 探索順がデバイスクラス単位のため、`--adapter` だけでは内蔵 GPU を単体測定できなかった | 実装済み |

## 6. 未確定のまま残っている点

- 0.95 の確定閾値、0.85 の再 OCR 間隔、0.7 の採用閾値の根拠。
- 行 ID の一致率フォールバックの閾値（現状 0.5）。
- 上端退出の判定に使う `exit_zone_lines`（現状 1.5 行）。
- 連続する `⇒` 行が折り返しか独立したログかを矩形から区別する方法。現状は折り返しと見なして `ambiguous_wrap` を付ける。
- 行頭テキストの検出漏れを、幾何以外の手がかり（前行の右端座標、字下げの一貫性など）で復元できるか。
- `timestamp` クラスの検出精度。学習済みだが精度は未検証であり、出力がないことをタイムスタンプ非表示の証拠とみなせない。
- 実際の FF14 での動作確認。
- AMD の GPU での実測。NVIDIA と Intel 内蔵では測ったが、AMD は未測定。
- Intel 内蔵 GPU で 30 FPS に届かない点を、間引き（検出を N フレームに 1 回）で補えるか。
- 戦闘の終了を 30 秒の無通信で判定する値の根拠。長い詠唱や移動、全滅後の立て直しで途切れないかを実ログで確認する必要がある。
- 戦闘の開始をダメージ・回復・敵視に限ってよいか。バフ付与だけの準備時間や、敵視だけが動く局面の扱い。
- `PetRegistry` の既定ペット 17 名が日本語クライアントで足りるか。英語クライアントの名前と、レベル帯で増えるペット（例: カーバンクルの上位種）の追随。
- ペット名が持ち主と同名になるケース（同名の別人のペット）を、`ActorIdentity` のワールドで切り分けられるか。ログにペットのワールドが出ない場合は名前だけが手がかりになる。
- `CaptureLogRecord` の 1488 バイト固定長を超える長さの行（折り返し結合で 1024 バイトを超える場合）を、切り詰めずに渡す必要があるか。
