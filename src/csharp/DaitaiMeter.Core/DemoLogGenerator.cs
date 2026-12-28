using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core;

/// <summary>
/// 動作確認用のバトルログを作る。
/// </summary>
/// <remarks>
/// <para>
/// FF14 を起動していなくても画面を確かめられるように、実際のバトルログと同じ形の
/// 1 行を作って <see cref="BattleLogParser"/> に通す。ダミーの集計結果を直接作るのでは
/// ないので、パーサーから画面までの経路がそのまま試せる。
/// </para>
/// <para>
/// 各メンバーの強さは乱数で決めるので順位に決まりはない。しばらく経つと強さを引き直すため、
/// 順位が入れ替わる様子も確かめられる。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed class DemoLogGenerator
{
    private const string Target = "模擬目標";

    /// <summary>強さを引き直す間隔 (ミリ秒)。</summary>
    private const long RetuneIntervalMs = 4_000;

    private const int MinBaseDamage = 4_000;
    private const int MaxBaseDamage = 26_000;

    private static readonly (string Name, string Action)[] Actors =
    {
        ("Calocen Rieti", "フェルクリーヴ"),
        ("Calm Vincent", "ブレード・オブ・ヴァラー"),
        ("Yuki Tsukishiro", "ピース・オブ・ミンダ"),
        ("Mirage Noir", "エナジードレイン"),
        ("Sora Aozaki", "サンダーガ系"),
        ("Rin Hoshimiya", "グレアガ"),
        ("Kai Ashford", "ヘヴィショット"),
        ("Nox Umbra", "シャドウストライク"),
    };

    private readonly Random _random;
    private readonly long _intervalMs;
    private readonly long[] _baseDamage;
    private long _nextMs;
    private long _nextRetuneMs;
    private ulong _sendId;
    private ulong _frameId;

    /// <summary>生成器を作る。</summary>
    /// <param name="startMs">最初のログの時刻 (ミリ秒)。</param>
    /// <param name="intervalMs">ログ 1 行を出す間隔 (ミリ秒)。</param>
    /// <param name="seed">乱数の種。同じ種なら同じ並びになる。</param>
    public DemoLogGenerator(long startMs, int intervalMs = 80, int seed = 20240607)
    {
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(intervalMs);

        _nextMs = startMs;
        _intervalMs = intervalMs;
        _random = new Random(seed);
        _baseDamage = new long[Actors.Length];
        for (var i = 0; i < _baseDamage.Length; i++)
        {
            _baseDamage[i] = NextBaseDamage();
        }

        _nextRetuneMs = startMs + RetuneIntervalMs;
    }

    /// <summary>次に出すログの時刻 (ミリ秒)。</summary>
    public long NextMs => _nextMs;

    /// <summary>指定時刻までのログを作る。</summary>
    /// <param name="nowMs">この時刻までのログを返す。</param>
    /// <returns>作ったログ。古い順。</returns>
    public IReadOnlyList<LogRecord> Advance(long nowMs)
    {
        if (nowMs < _nextMs)
        {
            return Array.Empty<LogRecord>();
        }

        var records = new List<LogRecord>();
        while (_nextMs <= nowMs)
        {
            if (_nextMs >= _nextRetuneMs)
            {
                Retune();
            }

            records.Add(Create(_nextMs));
            _nextMs += _intervalMs;
        }

        return records;
    }

    private LogRecord Create(long timestampMs)
    {
        var index = _random.Next(Actors.Length);
        var (name, action) = Actors[index];
        var baseDamage = _baseDamage[index];

        // OCR の読み違いを模して、たまに 1 文字だけ違う名前を混ぜる。
        if (_random.Next(40) == 0)
        {
            name = Misspell(name);
        }

        var critical = _random.Next(100) < 30;
        var directHit = _random.Next(100) < 25;
        var damage = (long)(baseDamage * (0.75 + (_random.NextDouble() * 0.5)));
        if (critical)
        {
            damage = (long)(damage * 1.6);
        }

        if (directHit)
        {
            damage = (long)(damage * 1.25);
        }

        var flags = critical && directHit
            ? "クリティカル&ダイレクトヒット！"
            : critical
                ? "クリティカル！"
                : directHit
                    ? "ダイレクトヒット！"
                    : string.Empty;

        var text = _random.Next(3) == 0
            ? $"{name}の攻撃⇒{flags}{Target}に[PHYS]{damage:N0}ダメージ。"
            : $"{name}の「{action}」⇒{flags}{Target}に[PHYS]{damage:N0}ダメージ。";

        _sendId++;
        _frameId++;

        return new LogRecord
        {
            SendId = _sendId,
            FrameId = _frameId,
            CaptureTimeMs = timestampMs,
            FirstSeenMs = timestampMs,
            Text = text,
            HasTimestamp = false,
            DamageType = (int)DamageType.Physical,
            Reason = "demo",
            Uncertain = false,
            Confidence = 1.0f,
            Status = "committed",
            SessionId = "demo",
        };
    }

    /// <summary>数人分の強さを引き直して、順位が入れ替わるようにする。</summary>
    private void Retune()
    {
        var count = 1 + _random.Next(2);
        for (var i = 0; i < count; i++)
        {
            _baseDamage[_random.Next(_baseDamage.Length)] = NextBaseDamage();
        }

        _nextRetuneMs += RetuneIntervalMs;
    }

    private int NextBaseDamage() => _random.Next(MinBaseDamage, MaxBaseDamage + 1);

    private static string Misspell(string name)
    {
        var index = name.IndexOf(' ');
        if (index < 0 || index + 2 >= name.Length)
        {
            return name;
        }

        // 姓の 1 文字を似た字に置き換える。類似度は 90% を超えるので同じ人に寄る。
        var characters = name.ToCharArray();
        characters[index + 1] = characters[index + 1] switch
        {
            'V' => 'W',
            'T' => 'Y',
            'N' => 'M',
            'A' => 'H',
            'H' => 'N',
            'R' => 'P',
            'K' => 'X',
            'S' => 'Z',
            _ => characters[index + 1],
        };

        return new string(characters);
    }
}
