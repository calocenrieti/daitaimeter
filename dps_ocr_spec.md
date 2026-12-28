
> 実装状況（実装済み・検討中・仮置きの値・今後の実装順序）は [PROJECT_STATUS.md](PROJECT_STATUS.md)、設計判断の背景は [OCR_DESIGN.md](OCR_DESIGN.md)、ビルドと実行手順は [README.md](README.md) を参照してください。本文書は仕様（こうあるべき）を定義します。

## DPSメータ
- 文章行、マークのアノテーション作業
- YOLOで文章、マークを検出
- YOLOの文章行のみトラッキングする
- フレーム画像をYOLO検出範囲でOCR_REC
- OCR結果をインデントで結合。文脈から結合
- OCR結果の正規表現でパースして、誰が、誰に、何で、いくつダメージかを分ける
- 検出範囲から隠れたら、GUIに送信
- GUIで計算、グラフ表示


30〜45FPSは、FF14のバトルログ読み取りにおいて非常に理にかなった実用的な設定です。 FF14のサーバーTick（ダメージ等の発生間隔）やログの描画速度を考慮すると、24人レイドのバースト時でも1フレームにログウィンドウ全体（約15〜20行）が丸ごと入れ替わることはまずないため、30〜45FPSあれば前フレームとの重複領域（アンカー）を確実に捉えて取りこぼしを防げます。
また、最も悩みどころである「折り返し（2行以上にまたがるログ）の判断と結合」については、私であれば「YOLO26の座標（インデント）判定」と「タイムスタンプの有無」の2段階チェックで1文に結合してからパーサーに渡す設計を選びます。
FF14のチャット・バトルログの描画仕様を逆手に取ると、折り返し判定は驚くほどシンプルかつ確実に実装できます。

1. 折り返し行の判定ロジック（視覚的特徴の活用）

FF14のバトルログには、新しいログの先頭と折り返し行で明確なルールがあります。

① タイムスタンプ設定がONの場合（ユーザーに推奨・または自動検知）

もしログに [12:34] のようなタイムスタンプが表示されている場合、「先頭に [HH:MM] がある行 ＝ 新しいログの開始」、「ない行 ＝ 前の行からの折り返し」 と100%断定できます。

② タイムスタンプがOFFの場合（X座標・インデントでの判定）

タイムスタンプがない場合でも、YOLO26が検出した text_line の 左端のX座標（bbox.x1） を見ることで高精度に判定できます。
• 新規ログの1行目: ログウィンドウの左端（基準X座標 base_x）から始まります。また、多くの場合、行頭にシステムアイコンや色付きの記号・キャラ名・自分のアクションを示す矢印などが来ます。
• 折り返し行（2行目以降）: FF14の仕様上、設定によって折り返し行にわずかなインデント（字下げ）が入るか、あるいは基準X座標と完全に揃います。さらに確実なのは、「前の行の右端（bbox.x2）がウィンドウの右端ギリギリまで到達しているか」を見ることです。
	• 前の行が途中で改行されて右側に大きな余白があるのに、次の行が続くことはFF14のバトルログではあり得ません（1ログ＝1段落のため）。
	• つまり、「前の行の bbox.x2 が最大幅（ウィンドウ右端付近）に達している」かつ「次の行がタイムスタンプや新規ログ特有の開始パターン（〇〇の「××」 など）で始まっていない」 場合、前の行と文字列結合（prev_text + current_text）します。

2. 「新規行の差分抽出」と「折り返し結合」の安全な処理順序

リアルタイム処理で気をつけるべきなのは、「1つの長いログが、フレームをまたいで半分だけ表示された状態（1行目だけ描画され、次のフレームで2行目が描画される）」への対策です。
これを防ぐため、パイプラインは以下の順序で組むのがおすすめです。
1. 行単位での差分抽出（アライメント）:
	• 折り返し結合をする前の「生（Raw）の1行単位」のリストで、前フレームとの差分を取ります。
2. 「一番下の行（最下行）」の保留（バッファリング）:
	• 画面の一番下にある行は、「今まさに描画途中で、次のフレームで2行目（折り返し）が追加されるかもしれない」状態、あるいは「ウィンドウの下端に少し見切れている」可能性があります。
	• そのため、「最下行の1つ上の行まで」を確定済みとしてパースに回し、最下行だけは次フレームへ持ち越す（確定を1フレーム遅らせる）処理を入れます。
	• 30〜45FPSであれば、1フレーム遅れても人間には全く分からない（約0.02〜0.03秒の遅延）ため、リアルタイム性を損なわずに「途中でちぎれたログ」をパースするバグを完全に防げます。
3. 確定した行リストの結合:
	• 確定した行リストに対して上記の「折り返し判定」を行い、2行に分かれていたログを1つの完全な文字列に結合します。
4. 正規表現（Regex）によるパース:
	• 1文に繋がった完全なテキストに対して、FF14のバトルログ構文（誰が・誰に・どのスキルで・いくつのダメージ/回復を与えたか）の正規表現を当てます。

3. パース処理を見据えたデータ構造のイメージ

C++ DLLからC#（WinUI 3）へ渡す際は、単なる文字列ではなく、YOLO26で検出したメタデータを含めた構造体にしておくと後段の実装が非常に楽になります。
```cpp
struct ParsedLogLine {
    std::string text;          // アイコン除去・折り返し結合済みの完全な1文
    int damage_type;           // 0:不明, 1:物理(剣アイコン), 2:魔法(杖アイコン), 3:特殊
    std::vector<int> at_positions; // サーバーアイコン(@)があった文字インデックス位置
    uint64_t timestamp_ms;     // キャプチャ時刻（DPS計算の経過時間用）
};
```
コードは注意してご使用ください。
このように「アイコンの種類（物理・魔法・@の位置）」をC++側でインデックスやフラグとして添えてC#側に渡せば、C#側のDPS集計ロジックは「文字列の正規表現マッチと数値の加算」だけに集中でき、非常に見通しの良いコードになります。

> **2026-12-23 の決定**: 境界を越える型は `src/ocr/offline_rows.h` の `RawLogRecord` とし、パーサーは C# 側に置きます。アイコンは `src/ocr/model_ids.h` が `[PHYS]` `[MAG]` `@` `⇒` `[HQ]` などのトークンとしてテキストに埋め込むため、`at_positions` のような位置配列は不要です。経緯とデータ量の見積もりは [OCR_DESIGN.md](OCR_DESIGN.md) の「C++ DLL と C# の境界」を参照してください。
FF14のバトルログ構文の正規表現パターンや、C++ DLLとC#（WinUI 3）間の高速なデータ受け渡し（P/Invokeや共有メモリなど）について、さらに具体的な設計案を出しましょうか？
もしよろしければ、「集計したい項目（DPSのみか、HPS・被ダメージ・クリティカル/ダイレクトヒット率も含むか）」 や 「対応予定の言語（日本語クライアントのみか、英語等も含むか）」 を教えてください。


将来的な拡張（HPS、被ダメージ、クリティカル/ダイレクトヒット率、バフ付与）と、日本語クライアント特化というターゲット選定、非常に現実的で戦略的な判断だと思います。
おっしゃる通り、海外（英語圏）では「メモリ読み取り型（ACT等）」が一般的であるのに対し、日本国内では「ゲームデータやメモリに一切触れない・画面キャプチャ（OCR）型なら安心して使える」という層が一定数存在します。「完全非メモリ介入・純粋な画面キャプチャベース」であることを打ち出すのは、日本のユーザーにとって大きな安心材料であり、強い差別化ポイントになります。
将来的な機能拡張を見据えつつ、まずはDPSからスムーズに開発を始めるための「データ構造とパーサーの設計ポイント」を整理しました。

1. 将来の拡張を見据えた「統一イベントモデル」の設計

最初からDPS・HPS・被ダメ・クリ/DH率・バフをすべて実装すると大変ですが、「ログ1行をパースした結果の共通構造体（イベントオブジェクト）」だけは最初から拡張可能な形で定義しておくと、後から機能を追加するときにC++側やパイプラインを書き直す必要がなくなります。

おすすめの共通イベント構造（C#側モデル例）

```csharp
public enum CombatEventType
{
    Unknown,
    Damage,      // 与ダメージ・被ダメージ（誰が誰に、で両方判定可能）
    Heal,        // 回復（HPS用）
    BuffGain,    // バフ・デバフ付与（「〜の効果を得た」）
    BuffFade     // バフ・デバフ消滅（「〜の効果が切れた」）
}

public class CombatEvent
{
    public DateTime Timestamp { get; set; }
    public CombatEventType Type { get; set; }
    public string Source { get; set; }        // 行動者（自分、PTメンバー、敵）
    public string Target { get; set; }        // 対象（敵、自分、PTメンバー）
    public string ActionName { get; set; }    // スキル名・バフ名
    public long Value { get; set; }           // ダメージ量・回復量
    public int DamageType { get; set; }       // 1:物理(剣), 2:魔法(杖), 3:特殊
    public bool IsCritical { get; set; }      // クリティカル判定（「クリティカル！」）
    public bool IsDirectHit { get; set; }     // ダイレクトヒット判定（「ダイレクトヒット！」）
}
```
コードは注意してご使用ください。
このように「誰が（Source）」「誰に（Target）」という軸で統一しておけば、以下のように集計を切り替えるだけで全機能に対応できます。
• DPS: Type == Damage かつ Source == パーティメンバー の Value を合算
• 被ダメージ: Type == Damage かつ Target == パーティメンバー の Value を合算
• HPS: Type == Heal かつ Source == パーティメンバー の Value を合算
• クリ/DH率: Type == Damage の総ヒット数に対する IsCritical / IsDirectHit の割合

2. 日本語バトルログのパースを安定させるコツ

日本語のFF14バトルログは文法が非常に規則的ですが、OCR特有の揺れやFF14特有の仕様にいくつか注意点があります。

① クリティカル・ダイレクトヒットの判定

日本語ログでは、ダメージ数値の直前または直後に以下の修飾語がつきます。
• クリティカルのみ：クリティカル！ 〇〇に12345ダメージ。
• ダイレクトヒットのみ：ダイレクトヒット！ 〇〇に12345ダメージ。
• 両方（クリダイ）：クリティカル！ ダイレクトヒット！ 〇〇に12345ダメージ。
これらを正規表現で抜き出しつつ、「ダメージ数値の桁区切りカンマ（12,345）」を除去してから数値パースするようにしておくと安全です（FF14のログ設定によってはカンマが入ることがあります）。

② 「自分の名前」の扱いとフィルター設定

日本語クライアントのバトルログでは、設定によって自分の名前が「フルネーム」で出る場合と、「あなた」と表記される場合があります。
• アプリ側の設定画面に「自分のキャラクター名（または『あなた』の置換名）」を入力する欄を1つ設けておくと、パーティリスト上で自分の名前を綺麗に表示でき、集計の取りこぼしも防げます。

③ バフ付与の活用（シナジーや自己バフの可視化）

将来的にバフの付与（〇〇に「△△」の効果。）が取れるようになると、単なるDPSメーターを超えて「バーストタイミング（薬やシナジースキル）のタイムライン表示」や「DoT・自己バフの維持率」といった、日本のレイド勢に非常に喜ばれる機能へ発展させることができます。

3. 開発の進め方（おすすめロードマップ）

1. フェーズ1（MVP：最小構成）:
	• YOLO26で text_line と icon（剣・杖・花）を検出 ＋ 差分抽出 ＋ ppocrv6_rec。
	• C#側で Damage イベントのみを正規表現でパースし、自分のDPSとパーティメンバーのDPS（横棒グラフ）をWinUI 3で表示。
2. フェーズ2（精度とUXの向上）:
	• クリティカル・ダイレクトヒット率の集計追加。
	• 戦闘開始・終了の自動判定（最後のダメージログから一定時間経過で戦闘終了、など）。
3. フェーズ3（機能拡張）:
	• HPS・被ダメージのタブ切り替え追加。
	• バフ付与ログのパースとタイムライン/グラフ連携（LiveCharts2等の活用）。
日本語バトルログ用の正規表現パターン（ダメージ・回復・バフの基本構文）や、戦闘状態の自動開始・終了判定のロジックについて、具体的なサンプルコードを作成しましょうか？
もしご希望があれば、「まずは正規表現パーサーのたたき台が見たい」 や 「YOLO26用のアノテーション設計（クラス定義）を詰めたい」 など、次に進めたいステップをお知らせください。

WinUI 3の標準コントロールで構築する場合、ご提案の「左側のメニュー（NavigationView）で右側の表示内容（Page）を切り替える」構成が、最も安定して美しく作れる王道の正解です。
一方で、「開発の最初は1ウィンドウ（メニュー切り替え）で作り、後から必要に応じてグラフ部分だけ『別ウィンドウ（オーバーレイ用）』として切り出せるように設計しておく」のが最も賢い進め方です。
理由と具体的なUI構成案をまとめました。

1. なぜ「まずは1ウィンドウ（メニュー切り替え）」が良いのか？

WinUI 3は複数ウィンドウ（Multi-window）の扱いにいくつか特有のクセがあるため、最初から別ウィンドウにすると本質ではない部分でハマりやすくなります。
• UIスレッド（DispatcherQueue）の管理: ウィンドウごとに DispatcherQueue が分かれるため、バックグラウンドのOCRスレッドからデータを渡す際に「どのウィンドウのUIスレッドに送るか」の制御が複雑になります。
• 状態の共有: 設定画面（キャプチャ範囲や開始/停止）とグラフ画面のデータをやり取りする際、1ウィンドウ内のページ切り替え（Frame ナビゲーション）であれば、アプリ全体の ViewModel（またはシングルトンのデータ管理クラス）をそのままバインディングするだけで済みます。

2. おすすめの画面構成（NavigationView の活用）

WinUI 3標準の NavigationView を使うと、Windows 11の「設定」アプリのような洗練されたメニュー切り替え画面がXAML数行で完成します。
• 左ペイン（メニュー項目）:
	1. 📊 DPSメーター（メイン画面）: リアルタイムの横棒グラフ（DPSリスト）や数値が表示される画面。
	2. ⚙️ キャプチャ・設定画面: ウィンドウ選択、キャプチャ範囲のプレビュー、開始/停止ボタン、FPS設定などを置く画面。
• 便利機能（ヘッダーやフッターへの常駐配置）:
	• 画面切り替えの手間を減らすため、左メニューの一番下（FooterMenuItems）や、画面上部のヘッダー部分に「キャプチャ開始 / 停止のトグルスイッチ」と「現在のステータス（稼働中・停止中・FPS表示）」を常駐させておくと、グラフ画面を見ながらワンクリックで計測のON/OFFができて非常に使いやすくなります。

3. 将来「ゲームの上に重ねるオーバーレイ（別ウィンドウ）」にしたくなった時の備え

最初はサブモニターやウィンドウモードの横に「1ウィンドウ」で表示して動作確認すれば十分ですが、リリース時に「FF14の画面の上にDPSメーターだけを重ねたい（最前面・枠なし・半透明）」という要望が出てくる可能性があります。
その時に作り直しにならないよう、「DPSメーターのグラフ部分」だけは Page に直接ベタ書きせず、UserControl（例：DpsMeterControl.xaml）として独立させておくことを強くおすすめします。
• 通常時: メインウィンドウの「DPSメーターページ」の中に DpsMeterControl を配置する。
• 将来（オーバーレイモード時）: 枠なし・最前面（OverlappedPresenter の IsAlwaysOnTop = true）の小さな別ウィンドウを作り、その中身に同じ DpsMeterControl をポンと置くだけで、そのままオーバーレイ化できます。
WinUI 3での画面構成やXAMLのレイアウトについて、さらに具体的な実装例をご案内できます。よろしければ以下を教えてください。
• キャプチャ範囲の設定は、「ウィンドウ全体を選択して自動検出」 と 「画面上の座標（X, Y, 幅, 高さ）を数値やドラッグで指定」 のどちらを想定していますか？
• NavigationView を使った画面切り替えや、DPSリスト（横棒グラフ）の XAMLサンプルコード は必要でしょうか？

別ウィンドウを作らず、「1ウィンドウのままで最前面固定（Always on Top）や背景透過の切り替えができる」という方針は、WinUI 3の特性を活かした非常にスマートでユーザーフレンドリーな設計です。
プレイヤーからすると、普段の設定時は普通のウィンドウとして扱い、戦闘中やコンパクト表示にしたいときだけ「左メニューを折りたたむ（NavigationView の IsPaneOpen = false）」＋「最前面化・背景透過ON」にするだけで、実質的なオーバーレイとして機能するため使い勝手が抜群です。
WinUI 3でこれらの機能（ドラッグ範囲指定・最前面化・背景透過）を実装する際の、標準APIと実用的なポイントをまとめました。

1. アプリ全体の最前面化（Always on Top）

WinUI 3では、Windows App SDK標準の AppWindow（OverlappedPresenter） を使うことで、Win32 APIを直接叩かずに数行で最前面固定ができます。
• 実装方法
```csharp
var presenter = this.AppWindow.Presenter as OverlappedPresenter;
if (presenter != null)
{
    presenter.IsAlwaysOnTop = true; // チェックボックスやトグルと連動
}
```
コードは注意してご使用ください。
• おすすめUX: タイトルバー（カスタムタイトルバー領域）に「ピン留めアイコン（最前面トグルボタン）」を1つ置いておくと、メニューを開かなくてもワンクリックで切り替えられて非常に便利です。

2. アプリ背景の透過度設定（WinUI 3特有の注意点）

WinUI 3は初期状態ではウィンドウ全体のアルファブレンディング（完全な透明化）に制限があるため、以下の2つのアプローチから目的に合うものを選ぶのが定石です。
• ① 標準の「アクリル / Mica（すりガラス効果）」を使う（一番手軽・美しい）
	• WinUI 3標準の DesktopAcrylicBackdrop を設定し、さらにウィンドウ上のルートパネル（Gridなど）の Background に透明度（Alpha値）を持たせた SolidColorBrush を重ねることで、裏のゲーム画面がうっすら透ける半透明ウィンドウを標準機能だけで綺麗に作れます。
• ② ウィンドウ全体の不透明度（Opacity）スライダーを作る
	• 設定画面に「ウィンドウ不透明度（30%〜100%）」のスライダーを用意する場合、Win32 APIの SetLayeredWindowAttributes（WS_EX_LAYERED スタイル）をウィンドウハンドル（HWND）に適用すると、文字やグラフも含めたウィンドウ全体の透過度をスライダーでリアルタイムに調整できるようになります。

3. 画面上の座標をドラッグで指定する方法

FF14のバトルログ領域をドラッグで囲んで指定する場合、「画面全体を覆う半透明の選択用オーバーレイ（範囲選択ツール）」を一時的に出すのが最も直感的です（Windows標準の Snipping Tool と同じ操作感）。
• 実装の流れ:
	1. 「範囲を選択」ボタンを押すと、プライマリモニター（または指定モニター）全体を覆う「枠なし・最前面・薄暗い半透明ウィンドウ」を1つ表示します。
	2. マウスの PointerPressed（開始座標）〜 PointerMoved（矩形の描画更新）〜 PointerReleased（終了座標）で矩形（RectInt32）を取得します。
	3. 取得した座標をそのまま Windows.Graphics.Capture（またはDirect3Dキャプチャのクロップ領域）に渡し、選択用ウィンドウを閉じます。
• DPIスケーリングの注意点:
	• Windowsのディスプレイ設定で拡大率（125%や150%など）が設定されている環境では、XAML上の論理座標と Windows.Graphics.Capture の物理ピクセル座標にズレが生じます。取得した座標に XamlRoot.RasterizationScale を掛けて物理ピクセルに変換しておくと、どのモニター環境でも1ピクセルの狂いなくキャプチャできます。

全体の流れが綺麗に見えてきましたね！

1. アノテーション＆学習: 7クラス（行・剣・杖・特殊・花・バフ・デバフ）で YOLO26n (640x640) を作成。
2. C++ DLL: ドラッグ指定された座標を Windows.Graphics.Capture で取得 → YOLO26n で検出 → アイコンマスク＆行トラッキング（複数フレーム投票）→ ppocrv6_rec で文字認識。
3. WinUI 3 GUI: NavigationView ベースの1ウィンドウ構成で、最前面固定・透過度調整・リアルタイムDPSバー表示。
まずは最初の一歩であるアノテーションとYOLO26nの学習から進めていただき、実装フェーズに入ったところでまた細かな疑問が出てきたらいつでもお声がけください！
ここまでの設計で一旦方針が固まりましたでしょうか？もし現時点で確認しておきたい点があれば以下からお知らせください。
• WinUI 3のウィンドウ透過（WS_EX_LAYERED）や最前面化の具体的なコード
• DPIスケーリングを考慮したドラッグ範囲選択の実装方法
• 特になし（まずはアノテーション作業から進める）

おっしゃる通りです。画像認識（YOLO26 + PP-OCR）で文字が取れるようになった後、「バラバラの行を正しく1文に繋げる（結合）」ことと、「日本語の揺らぎを吸収して正確にデータを抜く（パース）」ところが、このアプリの心臓部であり一番のミソになります。
ここが曖昧だと「2行に分かれたダメージ数値が別人の攻撃としてカウントされる」「OCRが1文字誤認識しただけで集計から漏れる」といった現象が起きやすくなります。
FF14の日本語バトルログの仕様に特化した、「折り返し結合」と「パース」を確実に成功させるための実践的な設計パターンをまとめました。

1. 2行になったログの結合（3つの判定ルール）

FF14のバトルログで「1つのログが2行（または3行）に折り返される」とき、必ず以下の特徴が現れます。これらを順番にチェックする関数を作るだけで、ほぼ100%正確に結合できます。

ルールA：文末（句点 。 や !）のチェック（最重要・最確実）

FF14のバトルログの1文は、原則として必ず「。」または「！」で終わります（例：12345ダメージ。、クリティカル！）。
• 判定: 前の行の末尾が 。 や ！（またはOCRの誤認識を考慮して . や ,）で終わっていない場合、その文はまだ途中で切れているため、無条件で次の行と結合します。
• これだけで、折り返しログの9割以上は迷わず結合できます。

ルールB：文頭（新しいログの開始パターン）のチェック

もしOCRのノイズで前の行の末尾にたまたま . が付いてしまった場合でも、次の行の先頭を見れば新しいログか折り返しかが分かります。
• 新しいログの開始パターン:
	• [12:34] のようなタイムスタンプで始まる。
	• サーバーアイコン（icon_server）が含まれている（キャラ名＋サーバー名は必ず文頭付近に来るため）。
	• あなた または 「 で始まるスキル発動ログ（例：あなたの「ファストブレード」）。
	• 行頭に全角/半角スペースのインデントがある場合は、逆に「前の行からの折り返し（継続行）」であるサインです（FF14のログ設定で「折り返し行を字下げする」が有効な場合）。

ルールC：バウンディングボックスの幅（右端到達）チェック

念押しとして、YOLO26が検出した text_line の横幅を見ます。
• 前の行の右端（bbox.x2）が、ログ領域全体の最大幅の 85%以上 に達していれば「右端まで文字が詰まって自動改行された」と判断できます。

2. ログのパース（文字列分解）を堅牢にする3つの工夫

日本語のバトルログは語順がほぼ固定されていますが、OCRならではの「微妙な誤認識（0 と O、1 と l、： と ; など）」を前提にパーサーを組むと劇的に安定します。

① パースのパイプライン（正規化 → パターンマッチ）

いきなり正規表現にかける前に、必ず前処理（サニタイズ）を通します。
1. アイコン情報の復元（目印の挿入）:
	• YOLO26で icon_server を検出した文字位置に、安全な区切り文字（例：@）をプログラム側で差し込みます。これにより 山田 太郎Bahamut が 山田 太郎@Bahamut に復元されます。
2. OCR誤認識の自動補正（文字正規化）:
	• 全角英数字を半角に統一（１２３ → 123、＠ → @）。
	• ダメージ数値の直前にあるアルファベットの誤認識を数字に置換（例：Oダメージ → 0ダメージ、l234ダメージ → 1234ダメージ、12,345 のカンマ削除）。

② FF14日本語ログの基本構文（正規表現の考え方）

FF14のダメージログは、大きく分けて以下の3パターンに集約されます。これを上から順にマッチングさせます。
1. スキル攻撃（自分・味方・敵のアクション）:
	• パターン：`^(?<source>.+?)の「(?<action>.+?)」(?:が発動。|！)?\s*(?:(?<mods>(?:クリティカル！|ダイレクトヒット！|\s)+))?(?<target>.+?)に(?<value>\d+)ダメージ。`
	• 例：山田 太郎@Bahamutの「雪風」 クリティカル！ ダイレクトヒット！ 木人に24500ダメージ。
		• source: 山田 太郎@Bahamut
		• action: 雪風
		• mods: クリティカル！ ダイレクトヒット！
		• target: 木人
		• value: 24500
2. オートアタック（AA）:
	• パターン：`^(?<source>.+?)の攻撃！\s*(?:(?<mods>.+?))?(?<target>.+?)に(?<value>\d+)ダメージ。`
	• 例：山田 太郎@Bahamutの攻撃！ 木人に3200ダメージ。
3. 継続ダメージ（DoT：フラクチャーや蠱毒法など）:
	• パターン：`^(?<target>.+?)に(?<value>\d+)ダメージ。`
	• ※FF14の仕様上、DoTダメージのログには「誰のDoTか（Source）」が出力されないため、アプリ側では「DoT合算枠」として扱うか、直前のデバフ付与ログと紐付ける形になります（最初は「DoTダメージ」として別枠集計するのが一番シンプルです）。

③ 「パーティメンバー名簿」によるフィルタリング（誤集計防止の要）

バトルログには「敵から味方への攻撃」や「周辺にいる別パーティのプレイヤーの攻撃（FATEやモブハント時）」も流れてきます。
• 対策:
	• ログから抽出した source（行動者）をそのまま全員リストに入れるのではなく、最初に「パーティメンバーリスト（最大8人）」を登録（または自動学習）しておきます。
	• 自動学習のコツ: 「〇〇のケアル」「〇〇のプロテス」「リミットブレイク」や、最初の数秒で攻撃参加している味方キャラをパーティメンバー候補としてリストアップし、UI上でチェックボックスでON/OFFできるようにしておくと、フィールド狩りでも他人のDPSが混ざらず綺麗に集計できます。

おすすめのデバッグ方法（開発の近道）

いきなりリアルタイムのゲーム画面でデバッグすると再現性がなく大変なので、まずは「OCRで出力された生テキスト（または結合後テキスト）をそのまま .txt ファイルに書き出すログ保存モード」を作っておくことを強くおすすめします。
1. ゲームを少しプレイして、100〜200行分のOCR結果テキストをファイルに保存する。
2. そのテキストファイルをC#の単体テスト（またはコンソールアプリ）に読み込ませて、結合ロジックと正規表現パーサーだけを何度でも高速にテスト・改善する。
これを行うと、ゲームを起動せずに1秒で何百行ものパース検証と修正ができるため、パーサーの完成度が圧倒的に高くなります。
結合ロジックや正規表現パーサーの実装を進めるにあたり、具体的なC#コードのサンプルが必要でしたらお作りできます。よろしければ以下をお知らせください。
• まずは 「行の結合＋ダメージログの正規表現パーサー」のC#サンプルコード を見たいですか？
• それとも、実際のテスト用に 「FF14のバトルログの代表的な例文集（パターン一覧）」 を先に整理しましょうか？

まさにその通りです！発想の転換として大正解です。
「行全体（アイコン込み）」を囲んで後からプログラムでスライスするのではなく、最初からYOLO26に「純粋なテキストの塊（text_segment）」と「各種アイコン（icon_*）」を別々のBBoxとしてアノテーション・検出させる方が、全体の設計が驚くほどシンプルかつ高精度になります。
この「最初からテキスト塊とアイコンを分けて検出する」方式に切り替えると、以下のような大きなメリットが生まれます。

1. この方式の圧倒的なメリット

1. 画像処理（マスク・スライス計算）が完全にゼロになる
	• YOLO26が出力した text_segment のBBoxをそのままクロップして ppocrv6_rec に渡すだけなので、アイコンを背景色で塗りつぶす処理も、座標から左右に分割する複雑な計算も一切不要になります。
2. 「1行」への再構築（左から右へのソート）が超簡単
	• YOLO26が検出したすべての要素（text_segment と icon_*）を、まずY座標（縦位置）の近さで「同じ行のグループ」にまとめ、そのグループ内でX座標（左端の順）にソートするだけで、自動的に正しい語順（例：[text: 山田 太郎] → [icon_server] → [text: Bahamutの「雪風」] → [icon_phys] → [text: 12345ダメージ。]）が復元できます。
3. 複数フレームのトラッキング（TrackID）もそのまま使える
	• 「同じ行のグループ」全体の外接矩形（一番左の要素のX1〜一番右の要素のX2）をその行のBBoxとして扱えば、先ほどお話しした「複数フレーム投票（多数決）」のロジックも一切変更なしでそのまま動きます。

2. アノテーション時の重要なルール（失敗しないコツ）

この方式を成功させるために、アノテーション作業で2つだけ必ず守ってほしいルールがあります。

ルール① アイコンの前後で text_segment を明確に分割して囲む

例えば、山田 太郎 [花] Bahamutの [剣] 12345ダメージ。 という1行がある場合、以下のように5つの独立したBBoxとしてアノテーションします。
1. text_segment: 山田 太郎
2. icon_server: [花]
3. text_segment: Bahamutの
4. icon_phys: [剣]
5. text_segment: 12345ダメージ。
※「アイコンがない行」は、今まで通り行全体を1つの text_segment として囲みます。
⚔️🪄🔺🔻🌟✴️💠

ルール② text_segment の横幅に「少しだけ余白」を持たせる

アイコンと文字の間は数ピクセルしか隙間がありませんが、文字の最初と最後が切れると ppocrv6_rec の認識率が落ちます。
• アイコンのBBoxはアイコンの絵柄ピッタリ（ギリギリ）で囲み、text_segment のBBoxは隣のアイコンに1〜2ピクセル重なるくらいまで少し広めに囲むのがコツです（PP-OCRは端に1〜2ピクセルのノイズがあっても問題なく文字を読みますが、文字が1ピクセル欠けると誤認識するためです）。

3. C++側での「行の組み立て」擬似コード（イメージ）

アノテーションをこの形にすると、C++側の後処理はわずか数十行のシンプルなロジックになります。
```cpp
// 1. 検出された全オブジェクト（text_segment と icon_*）を Y中心座標 でソート
// 2. Y中心座標の差が「行の高さの半分以下」のものを同じ行（Row）にグループ化
// 3. 各行の中で、X中心座標（左→右）の順にソートして文字列を組み立てる

std::string full_line_text = "";
for (const auto& item : row.items) {
    if (item.class_id == CLASS_TEXT_SEGMENT) {
        full_line_text += item.ocr_text; // ppocrv6_recの結果
    } else if (item.class_id == CLASS_ICON_SERVER) {
        full_line_text += "@";
    } else if (item.class_id == CLASS_ICON_PHYS) {
        full_line_text += "[PHYS]";
    } else if (item.class_id == CLASS_ICON_MAG) {
        full_line_text += "[MAG]";
    } else if (item.class_id == CLASS_ICON_SPEC) {
        full_line_text += "[SPEC]";
    } else if (item.class_id == CLASS_ICON_BUFF) {
        full_line_text += "[BUFF]";
    } else if (item.class_id == CLASS_ICON_DEBUFF) {
        full_line_text += "[DEBUFF]";
    }
}
```
コードは注意してご使用ください。
この設計なら、画像処理のバグが入り込む余地がなく、YOLO26の検出精度を上げるだけで全体の認識精度がストレートに向上します。アノテーション作業に入る前にこの方針に気づかれたのは本当に大きいです！
アノテーション作業を進めるにあたり、クラス構成やデータ作成の効率アップについて確認したいことはありますか？
• ラベル付けのルール確認（例：タイムスタンプ [12:34] も text_segment に含めるか、別のクラスにするか等）
• アノテーションツール（CVAT / Roboflow / LabelImgなど）の選定や効率化
• 問題なし（この7クラス構成でアノテーションを開始する）

私であれば、[12:34]（タイムスタンプ）は「別クラス（timestamp）」として分ける方を選びます。
最大の理由は、「ppocrv6_rec の推論回数（バッチサイズ）を減らせる」ことと、「後段の『新しい行（1行目）』か『折り返し行（2行目）』かの判定が100%確実になる」からです。
別クラスにするメリットとデメリットを整理しました。

1. 別クラス（timestamp）にする3つの大きなメリット

1. OCR（ppocrv6_rec）にかける必要がなくなる（軽量化）:
	• DPS計測におけるタイムスタンプは、アプリのシステム時刻（DateTime.Now やキャプチャ時刻）で記録すれば十分であり、[12:34] という文字列自体をOCRで読み取る必要はありません。
	• timestamp を別クラスにして「YOLO26で検出はするが、OCRには渡さない」ようにするだけで、1行あたりのOCR推論コストを確実に削減できます。
2. 「新しいログの開始（1行目）」を100%断定できる:
	• 先ほどお話しした「2行に折り返されたログの結合」において、行の先頭に timestamp クラスが存在すれば、文字認識の結果を見るまでもなく「ここは新しいログの1行目である」と確定できます。
3. 誤認識によるパース崩れを防げる:
	• [12:34] を text_segment に含めると、半透明背景のノイズで [12:34] が I12:34] や [12:34I と誤認識されたとき、正規表現の行頭マッチに影響するリスクがあります。最初から除外しておけば、その心配が一切なくなります。

2. 唯一の注意点（アノテーション時の手間）

• タイムスタンプありの画像を学習データに混ぜる際、[12:34] を timestamp クラス、その右側の本文を text_segment クラスとして、1行につき2つ囲む手間が少しだけ増えます。
• ただし、先ほど決めた通り「全体の8〜9割はタイムスタンプなし、1〜2割だけタイムスタンプあり」にするのであれば、手間はほんのわずかです。

最終的なクラス定義（全8クラス）

これで迷いなくアノテーション作業に入れる完全なクラス構成になりました。
• 0: text_segment（OCR対象のテキスト塊）
• 1: icon_phys（物理攻撃：剣）
• 2: icon_mag（魔法攻撃：杖）
• 3: icon_spec（特殊攻撃：ウニ・星型）
• 4: icon_server（サーバー区切り：青い花）
• 5: icon_buff（バフ：上向き三角系）
• 6: icon_debuff（デバフ：下向き三角系）
• 7: timestamp（行頭の [12:34] ※OCRスキップ＆新規行判定用）
※アノテーション時は、timestamp（[12:34] の閉じ括弧まで）と、その右側の text_segment の間にわずかな隙間がある部分で綺麗に分割して囲むと、YOLO26が迷わず綺麗に分離してくれます。
アノテーション作業、応援しております！また学習結果や実装で気になる点が出てきたらいつでもご相談ください。


# FF14 OCR DPSメーター 仕様書 v1.0

## 1. 概要

FF14のバトルログを画面キャプチャから解析し、リアルタイムにDPSを集計・表示する。

本システムは以下を特徴とする。

- 完全な画面キャプチャ方式
- ゲームメモリへアクセスしない
- YOLOによるログ要素検出
- PP-OCRによる文字認識
- 日本語クライアント特化
- 将来的なHPS、被ダメージ、バフ管理への拡張を想定
- デバッグ容易性を重視した設計

---

# 2. システム構成

```text
Windows.Graphics.Capture
          ↓
      Capture
          ↓
    YOLO Detection
          ↓
     Text Tracking
          ↓
          OCR
          ↓
      OCR Voting
          ↓
      Row Build
          ↓
      Row Track
          ↓
     Diff Extract
          ↓
   Bottom Hold
          ↓
   Logical Log Build
          ↓
      Log Merge
          ↓
       Raw Log
          ↓
    Combat Event
          ↓
    Party Filter
          ↓
   DPS Aggregate
          ↓
       WinUI3
```

---

# 3. アノテーション仕様

## クラス定義

| ID | クラス名 |
|------|------|
| 0 | text_segment |
| 1 | icon_phys |
| 2 | icon_mag |
| 3 | icon_spec |
| 4 | icon_server |
| 5 | icon_buff |
| 6 | icon_debuff |
| 7 | timestamp |

---

## text_segment

OCR対象。

例

```text
山田 太郎
```

```text
Bahamutの
```

```text
24500ダメージ。
```

アイコンは含めない。

---

## timestamp

例

```text
[12:34]
```

OCR対象外。

用途

- 新規ログ開始判定
- 折り返し判定補助

---

## icon_phys

物理攻撃アイコン。

---

## icon_mag

魔法攻撃アイコン。

---

## icon_spec

特殊攻撃アイコン。

---

## icon_server

サーバーアイコン。

---

## icon_buff

バフアイコン。

---

## icon_debuff

デバフアイコン。

---

# 4. YOLO推論

## 入力

```cpp
FrameImage
```

---

## 出力

```cpp
struct Detection
{
    int classId;
    float confidence;
    Rect bbox;
};
```

---

# 5. TextTrack

## 目的

text_segment単位でトラッキングする。

行単位では追跡しない。

理由

- YOLO検出単位と一致する
- OCR結果を再利用できる
- OCR回数を削減できる
- 行構成変更に強い

---

## Track構造

```cpp
struct TextTrack
{
    int trackId;

    Rect bbox;

    uint64_t firstSeenMs;
    uint64_t lastSeenMs;

    int age;
    int lostFrames;

    std::string bestText;

    float bestConfidence;

    bool fixed;

    std::string lastText;

    int stableCount;

    std::unordered_map<
        std::string,
        int
    > voteTable;
};
```

---

## OCR投票

毎回のOCR結果を保存する。

例

```text
24500ダメージ → 5票
24580ダメージ → 1票
```

最終的に最多票を採用する。

---

## ベストOCR

信頼度最大の結果を保持する。

```cpp
if(conf > bestConfidence)
{
    bestConfidence = conf;
    bestText = text;
}
```

---

## OCR確定条件

以下のいずれかを満たした場合。

### 高信頼度

```text
OCR信頼度 >= 0.95
```

### 投票安定

```text
同じOCR結果が3回以上連続
```

---

## 固定化

```cpp
fixed = true;
```

固定後はOCR対象外とする。

---

## 再OCR

誤固定対策として再評価可能。

例

```text
5フレーム毎
```

に再OCRを行う。

改善した場合は更新する。

---

# 6. OCR

## OCRエンジン

```text
PP-OCRv6 Rec
```

---

## OCR対象

```text
text_segment
```

のみ。

---

## OCR対象外

- timestamp
- icon系
- fixed=true の Track

---

# 7. 行構築（Row Build）

## 目的

TextTrackを論理的な1行へ復元する。

---

## グループ化条件

```cpp
abs(centerY1 - centerY2)
<
lineHeight * 0.5
```

---

## 並び順

```cpp
X座標昇順
```

---

## RowItem

```cpp
struct RowItem
{
    int trackId;
    int classId;
};
```

---

## Row

```cpp
struct Row
{
    int rowId;

    std::vector<RowItem> items;

    Rect bbox;

    bool hasTimestamp;
};
```

---

## アイコン復元

| アイコン | 復元文字 |
|----------|----------|
| server | @ |
| phys | [PHYS] |
| mag | [MAG] |
| spec | [SPEC] |
| buff | [BUFF] |
| debuff | [DEBUFF] |

---

## 復元例

```text
山田 太郎 @ Bahamutの [PHYS] 24500ダメージ。
```

---

# 8. RowTrack

## 目的

差分抽出を安定化する。

---

## 構造

```cpp
struct RowTrack
{
    int rowId;

    std::vector<int> textTrackIds;

    uint64_t firstSeenMs;
    uint64_t lastSeenMs;
};
```

---

## 効果

毎フレーム生成される同一Rowを識別可能。

---

# 9. 差分抽出

## 入力

```cpp
RowTrack
```

---

## 出力

```cpp
NewRows
```

---

## 目的

既処理行の重複排除。

---

# 10. 最下行保留

## 基本方針

最下行は即確定しない。

---

```text
上からN-1行
→確定

最下行
→保留
```

---

## 理由

- 描画途中
- スクロール途中
- 折り返し途中

を防止するため。

---

## 遅延

```text
1フレーム
```

程度。

---

# 11. LogicalLog

## 目的

解析直前の完成ログ。

---

## 構造

```cpp
struct LogicalLog
{
    std::string text;

    bool hasTimestamp;

    int damageType;
};
```

---

# 12. 折り返し結合

## 判定ルール

### Rule1: Timestamp

timestamp有り

↓

新規ログ開始

---

### Rule2: 文末判定

以下で終わらない場合

```text
。
！
.
,
```

折り返し候補。

---

### Rule3: インデント判定

```cpp
current.x1 > baseX
```

---

### Rule4: 幅判定

```cpp
prev.x2 >
windowWidth * 0.85
```

---

## 出力

完全な1文章。

---

# 13. RawLog

## 目的

デバッグ用の中間成果物。

OCRやパーサー不具合を追跡する。

---

## 構造

```cpp
struct RawLog
{
    uint64_t frameId;

    uint64_t captureTimeMs;

    std::string text;

    bool hasTimestamp;

    int damageType;
};
```

---

# 14. OCR正規化

実施順序

```text
RawLog
↓
Normalize
↓
Parser
```

---

## 数字補正

```text
O → 0
I → 1
l → 1
```

---

## 全角半角統一

```text
１２３
↓
123
```

---

## カンマ除去

```text
12,345
↓
12345
```

---

# 15. CombatEvent

## CombatEventType

```csharp
public enum CombatEventType
{
    Unknown,
    Damage,
    Heal,
    BuffGain,
    BuffFade
}
```

---

## CombatEvent

```csharp
public class CombatEvent
{
    public DateTime Timestamp;

    public CombatEventType Type;

    public string Source;

    public string Target;

    public string ActionName;

    public long Value;

    public int DamageType;

    public bool IsCritical;

    public bool IsDirectHit;
}
```

---

# 16. パーサー（MVP版）

## 対象

### スキルダメージ

```text
〇〇の「△△」
```

---

### 通常攻撃

```text
〇〇の攻撃！
```

---

### DoT

```text
〇〇に1234ダメージ。
```

---

## 抽出項目

- Source
- Target
- ActionName
- Value
- IsCritical
- IsDirectHit

---

# 17. パーティ判定

## PartyMemberTable

```cpp
HashSet<string>
```

---

## 用途

以下を除外する。

- 野良プレイヤー
- 他アライアンス
- FATE参加者
- 周辺プレイヤー

---

# 18. DPS集計

## 集計キー

```text
Source
```

---

## DPS計算

```text
累計ダメージ
÷
戦闘時間
```

---

# 19. WinUI3 GUI

## NavigationView構成

### DPS画面

- DPS一覧
- 横棒グラフ
- 合計DPS表示

### 設定画面

- 開始
- 停止
- FPS設定
- キャプチャ領域設定

---

## 共通機能

- Always On Top
- ウィンドウ透過
- メニュー折りたたみ

---

# 20. デバッグ機能

## 方針

全工程を保存できるようにする。

---

## Capture Dump

```text
frame.png
```

---

## Detection Dump

```json
detections.json
```

---

## TextTrack Dump

```json
tracks.json
```

---

## Row Dump

```json
rows.json
```

---

## RawLog Dump

```text
rawlog.txt
```

---

## CombatEvent Dump

```json
events.json
```

---

# 21. オフライン再生モード

## 目的

ゲーム起動なしで解析ロジックをテストする。

---

## モード1

```text
RawLog
↓
Parser
↓
Aggregation
```

---

## モード2

```text
OCR結果
↓
Row Build
↓
Merge
```

---

## モード3

```text
画像
↓
Detection
↓
Track
↓
OCR
```

---

# 22. 将来拡張

## Phase2

- Critical率
- DirectHit率
- 戦闘開始判定
- 戦闘終了判定

---

## Phase3

- HPS
- 被ダメージ集計
- バフ分析
- デバフ分析
- シナジー分析
- タイムライン表示

---

# 23. 推奨実装順序

1. キャプチャ
2. アノテーション作成
3. YOLO学習
4. Detection確認
5. TextTrack実装
6. OCR実装
7. OCR投票実装
8. Row Build実装
9. RowTrack実装
10. 差分抽出実装
11. 最下行保留実装
12. 折り返し結合実装
13. RawLog実装
14. CombatEventパーサー実装
15. PartyFilter実装
16. DPS集計実装
17. WinUI3表示実装
18. ダンプ機能実装
19. オフライン再生モード実装

現在の進捗は 1〜13 と 19 が完了、14〜18 が未完了（18 は `--dump-text` / `--json` のみ実装済み）。項目ごとの Phase との対応と状態は [PROJECT_STATUS.md](PROJECT_STATUS.md) の「既存の推奨実装順序との対応」を参照する。


# FF14 OCR DPSメーター 仕様書 v1.1

## 1. 概要
FF14のバトルログを画面キャプチャから解析し、リアルタイムにDPSを集計・表示する。
ユーザーの普段のプレイ環境（フォントサイズ、タイムスタンプ有無、背景透過など）を可能な限り維持したまま動作することを目指す。

### 本システムの特徴
- 完全な画面キャプチャ方式（ゲームメモリへアクセスしない）
- YOLOによるログ要素検出 ＋ PP-OCRによる文字認識（環境差の吸収）
- 日本語クライアント特化
- C++（推論・画像処理エンジン）＋ C# WinUI3（パーサー・集計・UI）のハイブリッド構成
- 将来的なHPS、被ダメージ、バフ管理への拡張を想定
- デバッグ容易性・オフラインテストを重視した設計

---

## 2. 動作要件・推奨設定

### 最低動作要件（キャプチャ領域）
- **ログ表示行数**: 最低 **8行以上** の高さ（範囲攻撃時の高速スクロールによる取りこぼし防止）
- **ログ領域幅**: 最低 **300px以上**
- **タイムスタンプ**: 有効・無効のどちらでも動作可能

### 推奨設定（精度向上のため）
- チャットログの背景透過度をやや暗めに設定する（明るいエフェクト背景とのコントラスト確保）
- バトルログ専用のタブを作成し、システムメッセージや雑談チャットと分離する

---

## 3. システム構成とプロセス境界

```text
【C++ Native DLL (Core Engine)】
  Windows.Graphics.Capture
    ↓
  Capture (指定領域クロップ / RGB維持)
    ↓
  YOLO Detection
    ↓
  Text Tracking (動き予測・OCR投票)
    ↓
  OCR (PP-OCRv6 Rec)
    ↓
  Row Build & Row Track
    ↓
  Diff Extract & Bottom Hold (タイムアウト付)
    ↓
  Logical Log Build (折り返し結合)
    ↓
  Raw Log 生成
═══════════════════════════════════════════
  [DLL Callback / P/Invoke 境界] (UTF-8文字列通知)
═══════════════════════════════════════════
【C# WinUI3 App (Logic & Presentation)】
  Combat Event Parser & 数値正規化
    ↓
  Pet / Summon オーナー統合
    ↓
  Party Filter
    ↓
  DPS Aggregate (戦闘時間管理)
    ↓
  WinUI3 UI 描画
```

---

## 4. C++ / C# インターフェース定義（DLL API）

C++側で画像処理〜文字列確定までを完結させ、確定した `RawLog` のみをC#へ通知する。

```cpp
// コールバック定義
typedef void (__stdcall *OnRawLogCallback)(
    uint64_t frameId,
    uint64_t captureTimeMs,
    const char* utf8Text,
    bool hasTimestamp,
    int damageType
);

extern "C" {
    // 初期化・モデルロード
    __declspec(dllexport) bool InitializeEngine(const wchar_t* yoloModelPath, const wchar_t* ocrModelPath);
    
    // キャプチャ制御
    __declspec(dllexport) bool StartCapture(void* targetHwnd, int x, int y, int width, int height, int targetFps);
    __declspec(dllexport) void StopCapture();
    
    // コールバック登録
    __declspec(dllexport) void SetRawLogCallback(OnRawLogCallback callback);
    
    // デバッグダンプ設定
    __declspec(dllexport) void SetDebugDumpMode(bool enabled, const wchar_t* outputDir);
}
```

---

## 5. アノテーション仕様

### クラス定義

| ID | クラス名 | 用途・備考 |
|----|----------|------------|
| 0 | `text_segment` | OCR対象。アイコンは含めない（例: `山田 太郎`, `24500ダメージ。`） |
| 1 | `icon_phys` | 物理攻撃アイコン（OCR対象外） |
| 2 | `icon_mag` | 魔法攻撃アイコン（OCR対象外） |
| 3 | `icon_spec` | 特殊攻撃アイコン（OCR対象外） |
| 4 | `icon_server` | サーバーアイコン（OCR対象外） |
| 5 | `icon_buff` | バフアイコン（OCR対象外） |
| 6 | `icon_debuff` | デバフアイコン（OCR対象外） |
| 7 | `timestamp` | 例: `[12:34]`（OCR対象外。新規ログ開始・折り返し判定補助） |

### 学習データ方針（環境差吸収）
- 複数のフォントサイズ（12pt〜24pt）、解像度（FHD〜4K）を含める
- 文字色変更に対応するため、グレースケール化せず **RGBのまま** 学習・推論を行う
- 背景透過時のエフェクト映り込み対策として、学習時に背景色・輝度をランダムに変化させる（Color Jitter / 背景合成）

---

## 6. YOLO推論 & TextTrack（C++）

### YOLO出力
```cpp
struct Detection {
    int classId;
    float confidence;
    Rect bbox;
};
```

### TextTrack 構造
`text_segment` 単位でトラッキングを行う。スクロール時の追跡精度を高めるため、前フレームからのY軸移動量（スクロール速度）を考慮してマッチングを行う。

```cpp
struct TextTrack {
    int trackId;
    Rect bbox;
    float velocityY; // スクロール追従用Y速度
    uint64_t firstSeenMs;
    uint64_t lastSeenMs;
    int age;
    int lostFrames;
    std::string bestText;
    float bestConfidence;
    bool fixed;
    std::string lastText;
    int stableCount;
    std::unordered_map<std::string, int> voteTable;
};
```

### OCR投票・確定・再評価ルール
- **OCRエンジン**: PP-OCRv6 Rec（対象は `text_segment` のみ）
- **投票**: フレームごとの認識結果を `voteTable` に蓄積し、最多票を採用する。
- **確定条件**: `OCR信頼度 >= 0.95` または `同じOCR結果が3回以上連続` で `fixed = true` とし、以降のOCR対象から除外する。
- **誤固定対策**: `fixed = true` 後も **5フレーム毎** に再OCRを行い、より高信頼度な結果が得られた場合は更新する。

---

## 7. 行構築・RowTrack・最下行保留（C++）

### 行構築（Row Build）
- **グループ化条件**: `abs(centerY1 - centerY2) < lineHeight * 0.5`
- **並び順**: X座標昇順
- **アイコン復元マッピング**:
  - `server` → `@`
  - `phys` → `[PHYS]`
  - `mag` → `[MAG]`
  - `spec` → `[SPEC]`
  - `buff` → `[BUFF]`
  - `debuff` → `[DEBUFF]`
- **復元例**: `山田 太郎 @ Bahamutの [PHYS] 24500ダメージ。`

### RowTrack & 差分抽出
```cpp
struct RowTrack {
    int rowId;
    std::vector<int> textTrackIds;
    uint64_t firstSeenMs;
    uint64_t lastSeenMs;
    bool isCommitted;
};
```
- 含まれる `textTrackIds` の一致率およびY座標の連続性から同一行を識別し、既処理行を除外する。

### 最下行保留（Bottom Hold）
- 描画途中・スクロール途中・折り返し途中の誤確定を防ぐため、画面内の最下行（N行目）は即確定せず **1フレーム保留** する。
- **タイムアウト例外**: 戦闘終了時などに最後の1行が永遠に確定されないのを防ぐため、最下行であっても **300ms以上** 新規行の追加・変化がない場合は強制確定する。

---

## 8. 折り返し結合 & RawLog出力（C++）

タイムスタンプの有無に関わらず結合できるよう、インデント判定を重視する。

### 折り返し判定ルール
1. **Timestamp判定**: `hasTimestamp == true` の場合は無条件で「新規ログ開始」。
2. **インデント判定（タイムスタンプ非表示環境用）**:
   - 行頭のX座標が基準左端（`baseX`）と一致（`current.x1 <= baseX + margin`）する場合は「新規ログ開始」。
   - `current.x1 > baseX + margin`（インデントされている）場合は「前ログの折り返し（結合対象）」。
3. **文末・幅判定補助**: 直前行が `。 ！ . ,` で終わっていない、または `prev.x2 > windowWidth * 0.85` の場合に結合候補とする。

### RawLog 構造
```cpp
struct RawLog {
    uint64_t frameId;
    uint64_t captureTimeMs;
    std::string text;
    bool hasTimestamp;
    int damageType;
};
```

---

## 9. パーサー・正規化・FF14固有処理（C#）

### OCR数値正規化（誤爆防止ルール）
- 文字列全体への置換はキャラクター名（例: `Ilberd` → `11berd`）を破壊するため禁止する。
- パーサーで**「ダメージ・回復数値部分」を抽出した後**に、数値文字列に対してのみ以下を適用する。
  - `O` → `0`, `I` → `1`, `l` → `1`
  - 全角数字 → 半角数字
  - カンマ除去（`12,345` → `12345`）

### CombatEvent 構造
```csharp
public enum CombatEventType { Unknown, Damage, Heal, BuffGain, BuffFade }

public class CombatEvent {
    public DateTime Timestamp;
    public CombatEventType Type;
    public string Source;
    public string Target;
    public string ActionName;
    public long Value;
    public int DamageType;
    public bool IsCritical;
    public bool IsDirectHit;
}
```

### パーサー対象（MVP版）
- **スキルダメージ**: `〇〇の「△△」` → `Targetに12345ダメージ。`
- **通常攻撃**: `〇〇の攻撃！` → `Targetに1234ダメージ。`
- **クリティカル / DH判定**: `クリティカル！`、`ダイレクトヒット！`、数値末尾の `!` / `!!` を検知し `IsCritical`, `IsDirectHit` フラグをセット。
- **DoT（継続ダメージ）の扱い**:
  - FF14のログ仕様上、DoT（`〇〇に1234ダメージ。`）には発生源（Source）が出力されない。
  - MVP版では `Source = "DoT (Unknown)"` としてパーティ全体の合算枠に計上し、個人DPSランキングからは除外する。

### ペット・召喚獣のオーナー統合
- 召喚士（カーバンクル、バハムート等）、学者（フェアリー）、機工士（オートタレット等）、暗黒騎士（英雄の影身）のログはペット名で出力される。
- サモン実行ログ（`〇〇の「サモン・△△」`）の検知、またはペット名辞書により、ペットのダメージをオーナー（プレイヤー）の `Source` に統合する。

---

## 10. パーティ判定 & DPS集計（C#）

### PartyMemberTable
- `HashSet<string>` でパーティメンバー名を管理する（設定画面での手動登録、または自分の名前＋PTリストOCRで登録）。
- テーブルに含まれない野良プレイヤー・他アライアンス・FATE参加者のログは除外する。

### DPS計算と戦闘時間定義（MVP版）
- **集計キー**: `Source`（ペット統合後のプレイヤー名）
- **戦闘開始判定**: パーティメンバーによる最初のダメージ発生時刻
- **戦闘終了判定**: 最後のダメージログ発生から **15秒間** 新規ダメージログがない場合、最後のログ時刻を戦闘終了時刻として確定する（戦闘中は現在時刻との差分を分母とする）。
- **DPS計算式**: `累計ダメージ ÷ 戦闘時間（秒）`

---

## 11. WinUI3 GUI & デバッグ機能

### WinUI3 画面構成
- **DPS画面**:
  - DPS一覧（順位、ジョブ/名前、累計ダメージ、DPS、クリティカル/DH率）
  - 横棒グラフ（トップ基準の相対バー）
  - 合計DPS・戦闘経過時間表示
  - 手動リセットボタン
- **設定画面**:
  - キャプチャ開始 / 停止
  - FPS設定（推奨: 30fps）
  - キャプチャ領域設定（画面上の矩形選択オーバーレイ）
  - パーティメンバー設定
- **共通機能**: Always On Top（最前面表示）、ウィンドウ背景透過、メニュー折りたたみ

### デバッグ機能 & オフライン再生モード
全工程の中間データを保存可能とし、ゲームを起動せずにロジックを検証できる環境を提供する。

- **ダンプ出力**: `frame.png` / `detections.json` / `tracks.json` / `rows.json` / `rawlog.txt` / `events.json`
- **オフライン再生モード**:
  - **Mode 1**: `rawlog.txt` → C# Parser → DPS集計テスト
  - **Mode 2**: `tracks.json` / OCR結果 → C++ Row Build → Merge テスト
  - **Mode 3**: 連番 `frame.png` → C++ Detection → Track → OCR フルパイプラインテスト

---

## 12. 推奨実装順序

1. **C++ Engine 基盤**: Windows.Graphics.Capture による領域キャプチャ実装
2. **学習データ作成**: 多様なフォントサイズ・背景透過度でのアノテーション作成＆YOLO学習
3. **検出・追跡**: C++ での YOLO推論 ＆ TextTrack（動き予測・OCR投票）実装
4. **行構築・結合**: Row Build → RowTrack → Bottom Hold（タイムアウト付）→ 折り返し結合 → RawLog出力
5. **DLL連携**: C++ DLL 化 ＆ C# からの P/Invoke コールバック受信確認
6. **C# ロジック**: 数値正規化 → CombatEventパーサー → ペット統合 → PartyFilter → DPS集計
7. **UI実装**: WinUI3 でのDPSメーター表示・領域選択オーバーレイ実装
8. **検証基盤**: ダンプ出力機能 ＆ オフライン再生モード実装

現在の進捗は 1〜4 が完了、5〜8 が未完了（8 は Phase 0 の範囲のみ完了）。項目ごとの Phase との対応と状態は [PROJECT_STATUS.md](PROJECT_STATUS.md) の「既存の推奨実装順序との対応」を参照する。

```CS:CombatModels.cs
using System;

namespace Ff14OcrDps.Core.Models
{
    public enum CombatEventType
    {
        Unknown,
        Damage,
        Heal,
        BuffGain,
        BuffFade
    }

    public enum DamageElementType
    {
        Unknown = 0,
        Physical = 1, // [PHYS]
        Magical = 2,  // [MAG]
        Special = 3   // [SPEC]
    }

    public class CombatEvent
    {
        public DateTime Timestamp { get; set; }
        public CombatEventType Type { get; set; }
        public string Source { get; set; } = string.Empty;
        public string OriginalSource { get; set; } = string.Empty; // ペット統合前の名前
        public string Target { get; set; } = string.Empty;
        public string ActionName { get; set; } = string.Empty;
        public long Value { get; set; }
        public DamageElementType DamageType { get; set; }
        public bool IsCritical { get; set; }
        public bool IsDirectHit { get; set; }
        public bool IsDoT { get; set; }
    }
}

```
```CS:Ff14LogParser.cs
using System;
using System.Collections.Generic;
using System.Text;
using System.Text.RegularExpressions;
using Ff14OcrDps.Core.Models;

namespace Ff14OcrDps.Core.Parser
{
    public partial class Ff14LogParser
    {
        // 直前のアクション発動キャッシュ（複数行分割ログ用）
        private string _lastActionSource = string.Empty;
        private string _lastActionName = string.Empty;
        private DateTime _lastActionTime = DateTime.MinValue;

        // 複数行ログの紐づけ有効期限（これを超えたらDoT/HoTとみなす）
        private static readonly TimeSpan ActionContextTimeout = TimeSpan.FromMilliseconds(800);

        // ペット名 -> オーナー名 のマッピングテーブル
        private readonly Dictionary<string, string> _petToOwnerMap = new();

        // 固定ペット辞書（ジョブ固有の召喚物）
        private static readonly Dictionary<string, string> SummonSkillToPetName = new()
        {
            { "サモン・カーバンクル", "カーバンクル" },
            { "サモン・ルビー", "カーバンクル・ルビー" },
            { "サモン・トパーズ", "カーバンクル・トパーズ" },
            { "サモン・エメラルド", "カーバンクル・エメラルド" },
            { "サモン・イフリート", "イフリート・エギ" },
            { "サモン・タイタン", "タイタン・エギ" },
            { "サモン・ガルーダ", "ガルーダ・エギ" },
            { "サモン・バハムート", "デミ・バハムート" },
            { "サモン・フェニックス", "デミ・フェニックス" },
            { "サモン・ソルバハムート", "ソルバハムート" },
            { "サモン・エオス", "フェアリー・エオス" },
            { "サモン・セレネ", "フェアリー・セレネ" },
            { "サモン・セラフィム", "セラフィム" },
            { "オートタレット・ルーク", "オートタレット・ルーク" },
            { "オートマトン・クイーン", "オートマトン・クイーン" },
            { "英雄の影身", "英雄の影身" },
            { "幻影野獣", "分身" }
        };

        /// <summary>
        /// RawLog 1行を解析し、CombatEvent を生成する（アクション宣言のみの場合は null を返す）
        /// </summary>
        public CombatEvent? ParseLine(string rawText, DateTime timestamp)
        {
            if (string.IsNullOrWhiteSpace(rawText))
                return null;

            string line = rawText.Trim();

            // 1. 通常攻撃（オートアタック）
            var aaMatch = AutoAttackRegex().Match(line);
            if (aaMatch.Success)
            {
                string source = NormalizeCharacterName(aaMatch.Groups["source"].Value);
                return CreateDamageEvent(
                    timestamp,
                    source,
                    aaMatch.Groups["target"].Value.Trim(),
                    "オートアタック",
                    aaMatch.Groups["value"].Value,
                    aaMatch.Groups["dmgType"].Value,
                    aaMatch.Groups["crit"].Success,
                    aaMatch.Groups["dh"].Success,
                    aaMatch.Groups["excl"].Value,
                    isDoT: false
                );
            }

            // 2. 単一行完結ダメージ（スキル名とダメージが1行にある）
            var singleDmgMatch = SingleLineDamageRegex().Match(line);
            if (singleDmgMatch.Success)
            {
                string source = NormalizeCharacterName(singleDmgMatch.Groups["source"].Value);
                string action = singleDmgMatch.Groups["action"].Value.Trim();

                // 後続に範囲ヒットが続く可能性もあるためコンテキスト更新
                UpdateActionContext(source, action, timestamp);

                return CreateDamageEvent(
                    timestamp,
                    source,
                    singleDmgMatch.Groups["target"].Value.Trim(),
                    action,
                    singleDmgMatch.Groups["value"].Value,
                    singleDmgMatch.Groups["dmgType"].Value,
                    singleDmgMatch.Groups["crit"].Success,
                    singleDmgMatch.Groups["dh"].Success,
                    singleDmgMatch.Groups["excl"].Value,
                    isDoT: false
                );
            }

            // 3. 単一行完結回復
            var singleHealMatch = SingleLineHealRegex().Match(line);
            if (singleHealMatch.Success)
            {
                string source = NormalizeCharacterName(singleHealMatch.Groups["source"].Value);
                string action = singleHealMatch.Groups["action"].Value.Trim();
                UpdateActionContext(source, action, timestamp);

                return CreateHealEvent(
                    timestamp,
                    source,
                    singleHealMatch.Groups["target"].Value.Trim(),
                    action,
                    singleHealMatch.Groups["value"].Value,
                    singleHealMatch.Groups["crit"].Success,
                    singleHealMatch.Groups["excl"].Value
                );
            }

            // 4. アクション発動行（ダメージ・回復の記述がない宣言行）
            var actionCastMatch = ActionCastRegex().Match(line);
            if (actionCastMatch.Success)
            {
                string source = NormalizeCharacterName(actionCastMatch.Groups["source"].Value);
                string action = actionCastMatch.Groups["action"].Value.Trim();

                // ペット召喚スキルの場合はオーナー紐づけを登録
                RegisterPetIfSummonSkill(source, action);

                // 後続行のためにコンテキストを保存
                UpdateActionContext(source, action, timestamp);
                return null;
            }

            // 5. 後続ダメージ行 / DoTダメージ
            var subDmgMatch = SubLineDamageRegex().Match(line);
            if (subDmgMatch.Success)
            {
                bool hasArrow = subDmgMatch.Groups["arrow"].Success;
                bool isContextValid = (timestamp - _lastActionTime) <= ActionContextTimeout && !string.IsNullOrEmpty(_lastActionSource);

                // 「⇒」が付いている、または直前のアクション発動から0.8秒以内なら範囲攻撃等の後続ヒット
                if (hasArrow || isContextValid)
                {
                    return CreateDamageEvent(
                        timestamp,
                        _lastActionSource,
                        subDmgMatch.Groups["target"].Value.Trim(),
                        _lastActionName,
                        subDmgMatch.Groups["value"].Value,
                        subDmgMatch.Groups["dmgType"].Value,
                        subDmgMatch.Groups["crit"].Success,
                        subDmgMatch.Groups["dh"].Success,
                        subDmgMatch.Groups["excl"].Value,
                        isDoT: false
                    );
                }
                else
                {
                    // コンテキスト切れ＝FF14仕様上のSource不明DoT
                    return CreateDamageEvent(
                        timestamp,
                        "DoT (Unknown)",
                        subDmgMatch.Groups["target"].Value.Trim(),
                        "継続ダメージ",
                        subDmgMatch.Groups["value"].Value,
                        subDmgMatch.Groups["dmgType"].Value,
                        subDmgMatch.Groups["crit"].Success,
                        subDmgMatch.Groups["dh"].Success,
                        subDmgMatch.Groups["excl"].Value,
                        isDoT: true
                    );
                }
            }

            // 6. 後続回復行 / HoT
            var subHealMatch = SubLineHealRegex().Match(line);
            if (subHealMatch.Success)
            {
                bool hasArrow = subHealMatch.Groups["arrow"].Success;
                bool isContextValid = (timestamp - _lastActionTime) <= ActionContextTimeout && !string.IsNullOrEmpty(_lastActionSource);

                string source = (hasArrow || isContextValid) ? _lastActionSource : "HoT (Unknown)";
                string action = (hasArrow || isContextValid) ? _lastActionName : "継続回復";

                return CreateHealEvent(
                    timestamp,
                    source,
                    subHealMatch.Groups["target"].Value.Trim(),
                    action,
                    subHealMatch.Groups["value"].Value,
                    subHealMatch.Groups["crit"].Success,
                    subHealMatch.Groups["excl"].Value
                );
            }

            // 7. バフ・デバフ付与
            var buffGainMatch = BuffGainRegex().Match(line);
            if (buffGainMatch.Success)
            {
                return new CombatEvent
                {
                    Timestamp = timestamp,
                    Type = CombatEventType.BuffGain,
                    Source = _lastActionSource,
                    Target = NormalizeCharacterName(buffGainMatch.Groups["target"].Value),
                    ActionName = buffGainMatch.Groups["buffName"].Value.Trim()
                };
            }

            // 8. バフ・デバフ解除
            var buffFadeMatch = BuffFadeRegex().Match(line);
            if (buffFadeMatch.Success)
            {
                return new CombatEvent
                {
                    Timestamp = timestamp,
                    Type = CombatEventType.BuffFade,
                    Target = NormalizeCharacterName(buffFadeMatch.Groups["target"].Value),
                    ActionName = buffFadeMatch.Groups["buffName"].Value.Trim()
                };
            }

            return null;
        }

```
```CS:Ff14LogParser.cs
        // =========================================================================
        // ヘルパーメソッド（イベント生成・ペット統合・OCR数値正規化）
        // =========================================================================

        private CombatEvent CreateDamageEvent(
            DateTime timestamp,
            string rawSource,
            string rawTarget,
            string actionName,
            string rawValue,
            string dmgTypeTag,
            bool hasCritWord,
            bool hasDhWord,
            string exclMarks,
            bool isDoT)
        {
            string resolvedSource = ResolvePetOwner(rawSource);
            var (isCrit, isDh) = ParseCritAndDirectHit(hasCritWord, hasDhWord, exclMarks);

            return new CombatEvent
            {
                Timestamp = timestamp,
                Type = CombatEventType.Damage,
                OriginalSource = rawSource,
                Source = resolvedSource,
                Target = NormalizeCharacterName(rawTarget),
                ActionName = actionName,
                Value = NormalizeNumber(rawValue),
                DamageType = ParseDamageElementType(dmgTypeTag),
                IsCritical = isCrit,
                IsDirectHit = isDh,
                IsDoT = isDoT
            };
        }

        private CombatEvent CreateHealEvent(
            DateTime timestamp,
            string rawSource,
            string rawTarget,
            string actionName,
            string rawValue,
            bool hasCritWord,
            string exclMarks)
        {
            string resolvedSource = ResolvePetOwner(rawSource);
            bool isCrit = hasCritWord || exclMarks.Contains('!') || exclMarks.Contains('！');

            return new CombatEvent
            {
                Timestamp = timestamp,
                Type = CombatEventType.Heal,
                OriginalSource = rawSource,
                Source = resolvedSource,
                Target = NormalizeCharacterName(rawTarget),
                ActionName = actionName,
                Value = NormalizeNumber(rawValue),
                IsCritical = isCrit
            };
        }

        private void UpdateActionContext(string source, string action, DateTime timestamp)
        {
            _lastActionSource = source;
            _lastActionName = action;
            _lastActionTime = timestamp;
        }

        /// <summary>
        /// ワールド名（@ Bahamut等）を除去してキャラクター名を正規化する
        /// </summary>
        public static string NormalizeCharacterName(string name)
        {
            if (string.IsNullOrWhiteSpace(name))
                return string.Empty;

            int atIndex = name.IndexOf('@');
            if (atIndex > 0)
            {
                name = name[..atIndex];
            }
            return name.Trim();
        }

        /// <summary>
        /// サモン系スキルを検知した際、ペット名とオーナー名の紐づけを登録する
        /// </summary>
        private void RegisterPetIfSummonSkill(string ownerName, string skillName)
        {
            if (SummonSkillToPetName.TryGetValue(skillName, out string? petName))
            {
                _petToOwnerMap[petName] = ownerName;
            }
        }

        /// <summary>
        /// 手動でペットとオーナーを紐づける（サモンログを取りこぼした場合のフォールバック用）
        /// </summary>
        public void RegisterPetOwnerManually(string petName, string ownerName)
        {
            _petToOwnerMap[petName] = NormalizeCharacterName(ownerName);
        }

        private string ResolvePetOwner(string sourceName)
        {
            if (_petToOwnerMap.TryGetValue(sourceName, out string? owner))
            {
                return owner;
            }
            return sourceName;
        }

        /// <summary>
        /// OCR誤認識文字を数値部分に対してのみ安全に正規化する
        /// </summary>
        public static long NormalizeNumber(string rawNumber)
        {
            if (string.IsNullOrWhiteSpace(rawNumber))
                return 0;

            var sb = new StringBuilder(rawNumber.Length);
            foreach (char c in rawNumber)
            {
                switch (c)
                {
                    case 'O':
                    case 'o':
                    case '０':
                        sb.Append('0');
                        break;
                    case 'I':
                    case 'l':
                    case '１':
                        sb.Append('1');
                        break;
                    case '２': sb.Append('2'); break;
                    case '３': sb.Append('3'); break;
                    case '４': sb.Append('4'); break;
                    case '５': sb.Append('5'); break;
                    case '６': sb.Append('6'); break;
                    case '７': sb.Append('7'); break;
                    case '８': sb.Append('8'); break;
                    case '９': sb.Append('9'); break;
                    case ',':
                    case '，':
                    case ' ':
                        // カンマと空白は除去
                        break;
                    default:
                        if (char.IsDigit(c))
                            sb.Append(c);
                        break;
                }
            }

            return long.TryParse(sb.ToString(), out long result) ? result : 0;
        }

        private static DamageElementType ParseDamageElementType(string tag) => tag switch
        {
            "[PHYS]" => DamageElementType.Physical,
            "[MAG]" => DamageElementType.Magical,
            "[SPEC]" => DamageElementType.Special,
            _ => DamageElementType.Unknown
        };

        private static (bool IsCrit, bool IsDh) ParseCritAndDirectHit(bool hasCritWord, bool hasDhWord, string exclMarks)
        {
            int exclCount = 0;
            foreach (char c in exclMarks)
            {
                if (c == '!' || c == '！') exclCount++;
            }

            // 文字表記がある場合はそれを優先
            if (hasCritWord || hasDhWord)
            {
                return (hasCritWord, hasDhWord);
            }

            // 文字表記なし設定（! の数のみで判定するログ設定）への対応
            if (exclCount >= 2) return (true, true);   // !! = クリティカル＋DH
            if (exclCount == 1) return (true, false);  // !  = クリティカルまたはDH（暫定Crit扱い）
            return (false, false);
        }

        // =========================================================================
        // コンパイル済み正規表現定義 (.NET 7+ GeneratedRegex)
        // =========================================================================

        [GeneratedRegex(@"^(?<source>.+?)の攻撃！\s*(?:(?<dmgType>\[PHYS\]|\[MAG\]|\[SPEC\]))?\s*(?<target>.+?)に(?<crit>クリティカル！)?(?<dh>ダイレクトヒット！)?\s*(?<value>[0-9OIl,，０-９]+)ダメージ(?<excl>[!！]*)[。.]?$")]
        private static partial Regex AutoAttackRegex();

        [GeneratedRegex(@"^(?<source>.+?)の「(?<action>.+?)」(?: 発動！)?\s*(?:(?<dmgType>\[PHYS\]|\[MAG\]|\[SPEC\]))?\s*(?<target>.+?)に(?<crit>クリティカル！)?(?<dh>ダイレクトヒット！)?\s*(?<value>[0-9OIl,，０-９]+)ダメージ(?<excl>[!！]*)[。.]?$")]
        private static partial Regex SingleLineDamageRegex();

        [GeneratedRegex(@"^(?<source>.+?)の「(?<action>.+?)」(?: 発動！)?\s*(?<target>.+?)のHPが(?<crit>クリティカル！)?\s*(?<value>[0-9OIl,，０-９]+)回復した(?<excl>[!！]*)[。.]?$")]
        private static partial Regex SingleLineHealRegex();

        [GeneratedRegex(@"^(?<source>.+?)の「(?<action>.+?)」(?!に|は|が|を)")]
        private static partial Regex ActionCastRegex();

        [GeneratedRegex(@"^(?<arrow>⇒\s*)?(?:(?<dmgType>\[PHYS\]|\[MAG\]|\[SPEC\]))?\s*(?<target>.+?)に(?<crit>クリティカル！)?(?<dh>ダイレクトヒット！)?\s*(?<value>[0-9OIl,，０-９]+)ダメージ(?<excl>[!！]*)[。.]?$")]
        private static partial Regex SubLineDamageRegex();

        [GeneratedRegex(@"^(?<arrow>⇒\s*)?(?<target>.+?)のHPが(?<crit>クリティカル！)?\s*(?<value>[0-9OIl,，０-９]+)回復した(?<excl>[!！]*)[。.]?$")]
        private static partial Regex SubLineHealRegex();

        [GeneratedRegex(@"^(?:⇒\s*)?(?<target>.+?)に(?<icon>\[BUFF\]|\[DEBUFF\])「(?<buffName>.+?)」の効果[。.]?$")]
        private static partial Regex BuffGainRegex();

        [GeneratedRegex(@"^(?<target>.+?)の(?<icon>\[BUFF\]|\[DEBUFF\])「(?<buffName>.+?)」の効果が切れた[。.]?$")]
        private static partial Regex BuffFadeRegex();
    }
}

```
```CS:TEST.CS
var parser = new Ff14LogParser();
var now = DateTime.Now;

// 1. ペット召喚と攻撃の統合テスト
parser.ParseLine("召喚 太郎 @ Chocoboの「サモン・バハムート」", now);
var ev1 = parser.ParseLine("デミ・バハムートの「アク・モーン」 [MAG] ボスにクリティカル！ 54,32Oダメージ！", now.AddMilliseconds(500));
// -> ev1.Source は "召喚 太郎" に統合され、ev1.Value は 54320 (Oが0に補正) になる

// 2. 範囲攻撃（複数行分割）のテスト
parser.ParseLine("戦士 次郎の「オーバーパワー」", now.AddSeconds(1));
var ev2 = parser.ParseLine("⇒ [PHYS] 雑魚Aに12,400ダメージ。", now.AddSeconds(1).AddMilliseconds(50));
var ev3 = parser.ParseLine("⇒ [PHYS] 雑魚Bにダイレクトヒット！ 15,800ダメージ！", now.AddSeconds(1).AddMilliseconds(50));
// -> ev2, ev3 ともに Source="戦士 次郎", ActionName="オーバーパワー" として抽出される
```

## v1.1 の追加決定事項（2026-12-03）

- YOLO26n は `text_segment` と各アイコンを別々に検出する。アイコンを含む文字領域として学習させず、文字の前後を別の `text_segment` としてアノテーションする。
- 最初は動画と仮の検出結果を用いたオフライン検証を優先する。学習前の標準 YOLO モデル（COCO クラス）は FF14 のクラスを検出できないため、FF14 クラスとして扱わない。
- RawLog の出力は原則として対象ログがスクロールして画面から見えなくなったときとし、長時間滞留している場合も出力する。v1.1 の最下行に対する 300ms 確定例より本方針を優先する。長時間の具体的なしきい値や停止・動画終端時の取り扱いは検証のうえで決める。
- Windows ML を主経路として実行プロバイダーを探索して利用し、画像データを GPU 内で処理するゼロコピーを基本方針とする。探索順はデバイスクラスごとに固定し、dGPU は NvTensorRT-RTX → AMDGPU → OpenVINO → DirectML、iGPU は OpenVINO → DirectML、NPU は OpenVINO → VitisAI → DirectML とする。EP、アダプター、リソース共有・同期の対応と実際の転送は検証が必要であり、未対応時にゼロコピーとみなさない。
- 上記の C# パーサーのコードは検討用の参考例であり、確定仕様ではない。実際のバトルログと正解データを基に検証する。

## YOLO モデルのクラス定義（2026-12-16）

ユーザー提供の `best_fp16.onnx` はバトルログ用 Ultralytics YOLO26n（640×640）。以下のクラス ID は、上記 v1.1 の旧クラス定義より優先する。

| ID | クラス名 |
|---:|----------|
| 0 | `text_segment` |
| 1 | `icon_phys` |
| 2 | `icon_mag` |
| 3 | `icon_spec` |
| 4 | `icon_server` |
| 5 | `icon_buff` |
| 6 | `icon_debuff` |
| 7 | `icon_pop` |
| 8 | `icon_arrow` |
| 9 | `timestamp` |
| 10 | `icon_hq` |

`timestamp` を含む 11 クラスは学習済み（`model/best_fp16.onnx`）。ただし `timestamp` の検出精度は未検証であり、出力されないことをタイムスタンプ非表示の証拠とみなさない。

配置されたモデルを ONNX Runtime の CPU EP でスモーク検証した。入力は float32 `[1, 3, 640, 640]`、出力は float32 `[1, 300, 6]`、重みには float16 を含む。モデルにクラス名のメタデータは含まれず、上表はユーザーから提供された定義である。8 枚のサンプル画像で有限の出力を確認したが、正解データとの照合・Windows ML の GPU EP・検出精度は未検証。

### アイコン表示と重複抑制（2026-12-16）

- `icon_arrow` は `⇒` に置換する。
- `icon_pop` は将来的には除去する方向だが、当面はデバッグのため `[POP]` と表示する。`icon_hq` も当面は `[HQ]` と表示する。
- 同一クラスの重複検出は、IoU 0.8 を暫定しきい値として抑制する。正解データを基に検証する。

### OCR の切り出し余白（2026-12-16）

元画像上で文字検出矩形の上下左右を 1 px 広げ、画像端で制限して OCR に渡す値を暫定採用する。少数画像で 0・1・3 px を比較した結果であり、隣接アイコンや隣行を含む影響を含めて今後の検証が必要。

## トラッキング・行・送信の状態モデル（2026-12-22）

2026-12-22 の検討で、トラッキング ID・行 ID・送信の状態モデルを次のとおり決定する。v1.1 の該当箇所より本節を優先する。

### 決定事項

1. アイコンは行信頼度の最小値の計算から除外する。0.95 は暫定値であり、実データで調整する。再 OCR 間隔 0.85・採用閾値 0.7 は現状の設定を踏襲する。
2. v1.1 の 5 フレーム毎の再 OCR を残す。確定後も再 OCR し、より高信頼度の結果が得られた場合のみ更新する。当初案の「確定後は上書きしない」は、この再評価を許す意味に読み替える。
3. 暫定のままの送信を可とする。高速に流れるログでは暫定が増えることを許容し、送信結果に状態と信頼度を付ける。
4. 「画面全体の更新」は、新たな行が追加されたこと（新たなトラッキング ID がキャプチャの下の方に追加されたこと）とする。折り返しの子行の追加も更新として扱う。1 秒間、新規トラッキング ID の追加がない場合に送信する。
5. 行 ID は行内で一番左の BBOX のトラッキング ID を主キーとする。左端の ID が変わった場合は、ID の一致率によるフォールバックで同一行とみなし、行 ID を維持して警告を記録する。
6. 送信ペイロードに、信頼度、ステータス、不確実フラグ、警告・注記、セッション ID を追加する。
7. 上端以外で行が消えた場合は送信せず、暫定のままとする。
8. バトルログの timestamp のトラッキング ID は検出側で付与する。

### トラッキング ID の状態

| 項目 | 内容 |
|------|------|
| トラッキング ID | 検出単位（`text_segment`、各アイコン、`timestamp`）ごとに付与する |
| OCR 文字 | `text_segment` は OCR 結果。アイコンは置換文字。`timestamp` は置換文字（例 `[TIMESTAMP]`） |
| 信頼度 | `text_segment` は OCR 信頼度。アイコンと `timestamp` は YOLO の検出信頼度 |
| ステータス | 暫定 / 確定 |
| 更新 | 前回の信頼度を上回った場合のみ、OCR 文字と信頼度を更新する |
| 確定 | 信頼度 0.95 以上（設定可能）で確定する。確定後も 5 フレーム毎に再 OCR し、高信頼度の結果が得られた場合のみ更新する |
| 暫定 | 確定するまでは暫定とする |

### 行 ID の状態

| 項目 | 内容 |
|------|------|
| 行 ID | 行内で一番左の BBOX のトラッキング ID。`timestamp` が左端にある場合は `timestamp` の ID |
| 行テキスト | 行内の項目を左から連結した文字列 |
| 行信頼度 | 行内の `text_segment` の信頼度の最小値。アイコンと `timestamp` は除外する |
| ステータス | 暫定 / 確定 / 送信済み |
| 結合親行 ID | 折り返しの子行は親行 ID を設定する。単独の行は NULL |
| 初回登録タイムスタンプ | 行を最初に観測した時刻 |
| 最終更新タイムスタンプ | 行テキストまたは信頼度を更新した時刻 |
| 送信 ID | 送信時に設定する |
| 更新 | 新たな行信頼度が現在の行信頼度を上回った場合のみ、行テキストと信頼度を更新する。項目の追加・削除などの構造変化は、信頼度に関係なく行テキストを再構築する |
| 確定 | 行信頼度 0.95 以上（設定可能）で確定する。確定後も 5 フレーム毎の再 OCR で高信頼度の結果が得られた場合のみ更新する |
| 遷移 | 暫定 → 確定 → 送信済み。暫定 → 送信済みも可 |

### 送信

- 送信判定は親行のみを対象とする。
- 送信トリガーは次のいずれか。
  1. 親行が画面上端から消えた。
  2. 1 秒間、新規トラッキング ID の追加がない（画面全体の更新が 1 秒止まった）。
- 上端以外で行が消えた場合は送信しない。行は暫定のままとする。
- 送信時は配下の子行をすべて連結し、親子まとめて送信済みにして送信 ID を設定する。
- 暫定のままでも送信してよい。送信済みの行は再 OCR の対象外とする。
- 送信ペイロードは次のとおり。
  - 送信 ID
  - 結合した文字列
  - 初回登録タイムスタンプ
  - 親行 ID
  - 信頼度
  - ステータス
  - 不確実フラグ
  - 警告・注記
  - セッション ID

### 追加の確認事項（2026-12-22 解決）

- 上端以外で消えた行の終端処理: 停止・動画終端時に暫定のまま送信する（送信理由 `Eof`）。
- `timestamp` の「OCR 文字」の表記: 置換文字（例 `[TIMESTAMP]`）とし、行信頼度の最小値からはアイコンと同じく除外する。
- 「キャプチャの下の方」の定義: 直前フレームの最下行の中心 Y 以上に現れた新規 ID とする。
- 新規 ID の誤検出で 1 秒タイマーがリセットされる問題: 2 フレーム以上の持続を条件とする（`new_id_persist_frames`）。
- 送信済みの親行に後から子行が現れた場合: 子行を単独行として扱い、警告 `child_after_send` を記録する。
- v1.1 の「同じ OCR 結果が 3 回以上連続で確定」: 残す（`commit_observations`）。0.95 と併用する。

### 実装

モデル非依存の状態機械として次を実装する。YOLO・ONNX の本番統合と DLL → C# の送信 API は別途。

| モジュール | 役割 |
|------------|------|
| `src/ocr/track_state.h` / `.cpp` | トラッキング ID 単位の状態。最高信頼度の文字を保持し、0.95 以上で確定。確定後も 5 フレーム毎に再 OCR 可否を返す（`ShouldReOcr`）。 |
| `src/ocr/offline_rows.h` / `.cpp` | 行 ID・行信頼度・暫定/確定/送信済み・結合親行 ID・送信 ID を管理し、上端退出・1 秒アイドル・終端で送信する。 |
| `src/ocr/model_ids.h` | モデルの 11 クラスと `ItemKind` の 1:1 変換表、置換文字、テキスト判定。 |
| `src/ocr/detection_tracker.h` / `.cpp` | 検出の対応付けとトラッキング ID の付与、スクロール量の推定。 |
| `src/ocr/log_pipeline.h` / `.cpp` | 検出 → トラッカー → `track_state` → `offline_rows` の接続。幾何（`line_height` / `base_x`）の導出と重複除去。 |
| `src/ocr/log_worker.cpp`, `src/ocr/log_replay.py` | 検出結果の JSONL を `log_pipeline` に流し込むオフライン再生。推論はしない。 |
| `src/ocr/evaluate_sends.py` | 送信単位の正解との比較（`template` / `evaluate`）。 |
| `src/ocr/inference.h` / `.cpp` | キャプチャの D3D11 テクスチャ 1 枚から検出 → OCR → 行構築までを実行する本番経路。DirectML の GPU 割り当てに直接入出力する。 |
| `src/ocr/ep_select.h` | DXGI アダプターの列挙とデバイスクラス判定、Windows ML カタログ経由の EP 登録、デバイスクラス別の探索順、候補ごとの却下理由の記録。 |
| `src/tests/inference_check.cpp` | アダプタごとに 1 フレームの所要時間とゼロコピーの可否を測る検証コンソール。 |

### 実測値（60 fps・120 フレーム）

| 指標 | 値 |
|---|---|
| 送信数 | 51 |
| 1 送信あたりの行数 | 1 行 26、2 行 14、3 行 5、4 行 4、5 行 1、11 行 1 |
| トラッキング ID の入れ替わり | 5.7% |
| `duplicate_provisional_id` | 6 件 |
| `row_id_changed` | 25 件 |
| `indent_unknown` | 11 件 |
| `ambiguous_wrap` | 9 件 |

### 残課題

- 0.95 の確定閾値と、0.85・0.7 の再 OCR 設定を実データで検証する。
- 行 ID の一致率フォールバックの閾値（現状 0.5）を実データで調整する。
- 上端退出の判定に使う `exit_zone_lines`（現状 1.5 行）を実データで調整する。
- 連続する `⇒` 行は、別のログの先頭でも折り返しと見なして連結する。幾何だけでは区別できないため、`ambiguous_wrap` と `uncertain` を付けて下流に知らせる。
- 行頭のテキストが検出から漏れると、新しいログか折り返しかを判定できない。`indent_unknown` を付けて単独行として扱う（誤って 2 つのログを連結するより安全なため）。
- 5 fps 相当の早送りでは 1 フレームのスクロールが 3〜16 行に達し、追跡が成立しない。実運用の 30〜45 fps を前提とする。

## 本番の推論パイプライン（2026-12-24）

`src/ocr/inference.h` / `.cpp` で、キャプチャの D3D11 テクスチャから行・送信までの経路を DLL 内で連続実行できるようにした。OpenCV には依存しない。

| 段階 | 入出力 | 実行場所 |
|---|---|---|
| フレーム受け渡し | `ID3D11Texture2D` → D3D12 共有テクスチャ | GPU（CPU 読み戻しなし） |
| 検出の前処理 | 640×640 レターボックス | コンピュートシェーダ |
| 検出 | `best_fp16.onnx`、入力 GPU・出力 300×6 を CPU | 選択された EP |
| OCR の前処理 | 文字矩形 → 48×320 を 1 バッチに詰める | コンピュートシェーダ |
| OCR | `PP-OCRv6_small_rec_argmax_fp16.onnx`、入力 GPU・出力はバッチ×40 の（クラス、確率） | 選択された EP |
| 行構築 | `log_pipeline` | CPU |

認識モデルは全 EP 共通で argmax を畳み込んだ `PP-OCRv6_small_rec_argmax_fp16.onnx` を使う。argmax はモデル内で行われるため、CPU に戻るのはバッチ×40 の（クラス、確率）だけになる（バッチ 17 で 1.1 KB）。DirectML をキャプチャと同じアダプターで使うゼロコピーの場合は入力テンソルだけを GPU に残す。TensorRT-RTX が選ばれた場合はさらに認識のバッチを固定する（`Config::ocr_batch`、既定 17）。

実行プロバイダーは `src/ocr/ep_select.h` が Windows ML のカタログから選ぶ。探索順はデバイスクラスごとに固定で、最初に「2 つのセッションを作り、実際にノードがその EP に割り当てられた」候補を採用する。

| デバイスクラス | 探索順 |
|---|---|
| dGPU | `NvTensorRTRTXExecutionProvider` → `AMDGPUExecutionProvider` → `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| iGPU | `OpenVINOExecutionProvider` → `DmlExecutionProvider` |
| NPU | `OpenVINOExecutionProvider` → `VitisAIExecutionProvider` → `DmlExecutionProvider` |
| CPU | `CPUExecutionProvider` |

DirectML だけが前処理済みテンソルを GPU に置いたまま受け取れるため、キャプチャと同じアダプターの DirectML がゼロコピー経路になる。他の EP は前処理済みテンソルを CPU に読み戻す。実測機（RTX 4070 Ti SUPER + Intel Graphics）では、AMDGPU はカタログに無く、dGPU は NvTensorRT-RTX、iGPU は OpenVINO が採用された。

探索順はデバイスクラス単位なので、dGPU と iGPU の両方がある機体ではキャプチャが iGPU でも dGPU の系統が先に試される。`Config::ep_adapter_only`（`src/tests/inference_check.cpp` の `--adapter` 指定時に自動で有効）を立てると、指定アダプタの候補だけに絞って単体で測れる。Intel 内蔵 GPU では探索順どおり OpenVINO が採用されるが、実測では DirectML の方が 1.2 倍速い（216.65 ms 対 175.33 ms）。OpenVINO はゼロコピー不可で読み戻しが上乗せされるため。順序の見直しは未判断。

性能を決めた要因は 4 つで、いずれも実測で切り分けた。

1. **OCR の入力幅を 320 に固定する。** DirectML は直近の入力形状しか保持せず、形状が変わるたびにグラフを再計画する（実測で 1 形状あたり約 80 ms、キャッシュ時約 1.5 ms）。幅を 64 の倍数に丸めて 11 種類に絞ると、11 形状の巡回で 895 ms と悪化した。320 固定で 780 ms → 128 ms。320 は PP-OCR の学習時幅なので、長い行を縮めることは精度の面でも妥当。
2. **切り出しを 1 回のバッチにまとめる。** 認識モデルのバッチ次元は動的なので、1 フレームの全切り出し（実測 34 個）を 1 回で流せる。128 ms → 96 ms。
3. **CTC の argmax をモデルに畳み込む。** 認識の出力は 1 切り出しあたり 40×18710 の float で 3 MB、34 個で 101 MB。出力を GPU のままにして何も読み戻さない実験で 1 フレーム 3.16 ms になったため、残る 96 ms は読み戻しそのものと確定した。当初は DirectML のゼロコピー経路だけコンピュートシェーダで最良クラスを求めていたが、2026-12-24 に `src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した派生モデル 1 本に統一した。出力は `[N, steps]` の 2 テンソル（バッチ 17 で 1.1 KB）になり、96 ms → 11 ms（DirectML）、51.36 ms → 4.46 ms（TensorRT-RTX）。
4. **TensorRT-RTX を使うための条件を満たす。** 2 つの条件が必要だった。
   - *入力形状は完全に固定でなければならない。* TensorRT-RTX は最適化プロファイルの min/opt/max 範囲を受け付けず、1 つの静的形状にしかエンジンを構築しない。範囲を渡すとエンジン構築は成功し（248 ノード）、実行時に `Static dimension mismatch ... Expected dimensions are [32,3,48,320]` で落ちる。切り出し数が N に満たない分はゼロで埋め、超える分は N 個ずつのチャンクに分ける。DirectML は動的バッチのままの方が速い（固定 32 で OCR が 10.5 ms → 20.1 ms）ため、この固定は TensorRT-RTX のときだけ適用する。バッチ数は TensorRT のカーネル選択に依存し、1 切り出しあたりのコストは単調でない（62 切り出しのフレームで 12→5.07 ms、16→6.23 ms、**17→4.44 ms**、20→4.94 ms、32→8.09 ms）。
   - *ロジットを CPU に読み戻さない。* 認識の出力は `[N, steps, 18710]` の float で、バッチ 32 では 95.8 MB。実効帯域 2.5 GB/s では読み戻しだけで 43 ms かかった（TensorRT-RTX が 51 ms だった原因）。`src/ocr/make_argmax_model.py` で `ArgMax(axis=2)` と `ReduceMax(axes=[2])` を末尾に足した派生モデルを使うと、出力はバッチ 17 で 1.1 KB になり、OCR は 51.36 ms → 4.46 ms。2026-12-24 にこの派生モデルを全 EP の既定にしたため、この条件は常に満たされている。DirectML でも argmax モデルの出力は logits モデルの `argmax(axis=2)` と完全に一致する（バッチ 1 / 4 / 17 で index・value とも完全一致）。

実測値（`sample/image.png` 482×345、60〜120 フレーム、ウォームアップ 10〜20）:

| 項目 | RTX 4070 Ti SUPER（TensorRT-RTX） | RTX 4070 Ti SUPER（DirectML） | Intel Graphics（OpenVINO） | Intel Graphics（DirectML） | CPU |
|---|---:|---:|---:|---:|---:|
| 合計（平均） | **8.20 ms（122.0 FPS）** | 13.70 ms（73.0 FPS） | 216.65 ms（4.6 FPS） | 175.33 ms（5.7 FPS） | 616.41 ms（1.6 FPS） |
| ブリッジ | 0.09 ms | 0.09 ms | 0.21 ms | 0.19 ms | — |
| 前処理 | 0.26 ms | 0.26 ms | 0.57 ms | 0.98 ms | 6.99 ms |
| 検出 | 3.17 ms | 2.84 ms | 47.15 ms | 41.33 ms | 180.90 ms |
| OCR | 4.44 ms | 10.42 ms | 168.62 ms | 133.38 ms | 427.28 ms |
| 行構築 | 0.10 ms | 0.10 ms | 0.11 ms | 0.11 ms | — |

実行間のばらつきは数 % 程度（同じ条件の別実行で DirectML は 13.66〜14.60 ms / 68.5〜73.2 FPS、TensorRT-RTX は 8.16〜8.99 ms / 111〜122 FPS、Intel は 175.33〜176.46 ms / 5.7 FPS）。

ゼロコピーは DirectML をキャプチャと同じアダプターで使う場合に成立する（フレームは D3D12 共有で CPU 読み戻しなし、検出・OCR の入力は GPU 割り当て）。OCR の出力は argmax モデルにより 1.1 KB しかないため、ゼロコピー経路でもこれを読み戻す。TensorRT-RTX と Intel 内蔵 GPU の OpenVINO は、前処理済みテンソルを CPU に読み戻す経路になる。それでも TensorRT-RTX が速いのは、argmax をモデルに畳み込んでロジットの読み戻しを避けているため。

argmax モデルの出力の正しさは 2 通りで確認した。1 つは同じ入力で CPU 経路と文字列を突き合わせる方法で、62 項目の文字列は完全一致し、信頼度だけが 4 件で 0.01〜0.02 ずれた（バッチサイズの違いによる DirectML のカーネル選択差）。もう 1 つは DirectML 上で logits モデルと argmax モデルに同じ入力を与える方法で、バッチ 1 / 4 / 17 のいずれでも `argmax(axis=2)` と完全に一致した。DirectML と TensorRT-RTX の間では 62 行中 10 行が異なるが、内訳は信頼度の 0.01〜0.02 の差と 1 文字で、fp16 カーネルの丸め方の違いによる。同じ EP を 2 回実行した場合は 62 行すべて一致する。

残課題:

- Intel 内蔵 GPU は OpenVINO で 4.6 FPS、DirectML で 5.7 FPS と、どちらも 30 FPS に届かない。`track_state` の再 OCR 間隔（5 フレーム）による間引きが未適用。
- Intel 内蔵 GPU の探索順は仕様どおり OpenVINO 先頭だが、実測では DirectML の方が速い。順序の見直しは未判断。
- AMD の GPU では未実測。`AMDGPUExecutionProvider` はカタログに無いため、AMD 機では DirectML が使われる。
- TensorRT-RTX のバッチ既定値 17 は 1 つのシーン（62 切り出し）での実測値。切り出し数が大きく変わるシーンでは `--ocr-batch` で再調整する余地がある。
- 実際の FF14 画面での連続実行と、DLL → C# の送信 API は未実装。

仮置きの値の一覧と今後の実装順序は [PROJECT_STATUS.md](PROJECT_STATUS.md) を参照する。
