using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core;

/// <summary>DPS 画面の 1 行が何を表すか。</summary>
public enum DpsRowKind
{
    /// <summary>パーティ平均。</summary>
    Average = 0,

    /// <summary>名前を表示する登録者。</summary>
    Registered,

    /// <summary>匿名のパーティメンバー。</summary>
    Member,
}

/// <summary>DPS 画面の 1 行。</summary>
/// <param name="Key">並べ替えても変わらない識別子。</param>
/// <param name="Kind">行の種類。</param>
/// <param name="Label">表示する名前。</param>
/// <param name="Dps">1 秒あたりのダメージ。</param>
/// <param name="Damage">累積ダメージ。</param>
/// <param name="Ratio">1 位を 1.0 とした割合。</param>
/// <param name="IsRegistered">登録者の行か。</param>
public sealed record DpsRow(
    string Key,
    DpsRowKind Kind,
    string Label,
    double Dps,
    long Damage,
    double Ratio,
    bool IsRegistered = false);

/// <summary>DPS 画面に出す行のまとまり。</summary>
public sealed class DpsRowSet
{
    /// <summary>表示するものが無い状態。</summary>
    public static readonly DpsRowSet Empty = new(null, null, Array.Empty<DpsRow>(), 0, 0, 0, 0);

    /// <summary>行のまとまりを作る。</summary>
    public DpsRowSet(
        DpsRow? average,
        DpsRow? registered,
        IReadOnlyList<DpsRow> members,
        double maxDps,
        long totalDamage,
        double totalDps,
        double durationSeconds)
    {
        Average = average;
        Registered = registered;
        Members = members;
        MaxDps = maxDps;
        TotalDamage = totalDamage;
        TotalDps = totalDps;
        DurationSeconds = durationSeconds;
    }

    /// <summary>パーティ平均の行。データが無ければ <see langword="null"/>。</summary>
    public DpsRow? Average { get; }

    /// <summary>登録者の行。登録者がいない、または戦闘にいなければ <see langword="null"/>。</summary>
    public DpsRow? Registered { get; }

    /// <summary>登録者以外のメンバー。DPS の高い順。</summary>
    public IReadOnlyList<DpsRow> Members { get; }

    /// <summary>1 位の DPS。割合の基準。</summary>
    public double MaxDps { get; }

    /// <summary>合計ダメージ。</summary>
    public long TotalDamage { get; }

    /// <summary>合計 DPS。</summary>
    public double TotalDps { get; }

    /// <summary>計測時間 (秒)。</summary>
    public double DurationSeconds { get; }

    /// <summary>表示する行があるか。</summary>
    public bool HasData => Average is not null || Registered is not null || Members.Count > 0;
}

/// <summary>集計結果を DPS 画面の行に変換する。</summary>
public static class DpsRowBuilder
{
    /// <summary>パーティ平均の行の識別子。</summary>
    public const string AverageKey = "avg";

    /// <summary>登録者の行の識別子。</summary>
    public const string RegisteredKey = "self";

    /// <summary>メンバーの行の識別子の接頭辞。</summary>
    public const string MemberKeyPrefix = "actor:";

    /// <summary>パーティ平均の行に出す見出し。</summary>
    public const string AverageLabel = "パーティ平均";

    /// <summary>集計結果を表示用の行に変換する。</summary>
    /// <param name="snapshot">集計結果。無ければ空のまとまりを返す。</param>
    /// <param name="anonymizer">名前の置き換え。登録者名もここから取る。</param>
    /// <param name="anonymizePlayers">プレイヤー名を匿名ラベルに置き換えるか。</param>
    /// <param name="partySize">パーティ平均の計算に使う人数。</param>
    /// <returns>表示用の行。</returns>
    public static DpsRowSet Build(
        DpsSnapshot? snapshot,
        NameAnonymizer anonymizer,
        bool anonymizePlayers = true,
        int partySize = AppSettings.DefaultPartySize)
    {
        ArgumentNullException.ThrowIfNull(anonymizer);
        ArgumentOutOfRangeException.ThrowIfLessThan(partySize, AppSettings.MinPartySize);

        if (snapshot is null || snapshot.Actors.Count == 0)
        {
            return DpsRowSet.Empty;
        }

        // OCR の読み違いで同じ人が複数の行為者に分かれることがあるので、
        // 匿名ラベルが同じなら 1 人にまとめてから行を作る。
        var merged = new List<MergedActor>(snapshot.Actors.Count);
        var indexByLabel = new Dictionary<string, int>(StringComparer.Ordinal);

        foreach (var actor in snapshot.Actors)
        {
            var label = anonymizePlayers
                ? anonymizer.Resolve(actor.Name, actor.World)
                : DisplayName(actor);
            if (!indexByLabel.TryGetValue(label, out var index))
            {
                index = merged.Count;
                indexByLabel.Add(label, index);
                merged.Add(new MergedActor(label));
            }

            var entry = merged[index];
            entry.Damage += actor.Damage;
            entry.Dps += actor.Dps;
            entry.HasPlayer |= !actor.IsPet;
            entry.IsRegistered |= anonymizer.IsRegistered(actor.Name);
        }

        var maxDps = 0.0;
        foreach (var entry in merged)
        {
            if (entry.Dps > maxDps)
            {
                maxDps = entry.Dps;
            }
        }

        DpsRow? registeredRow = null;
        var members = new List<DpsRow>(merged.Count);

        foreach (var entry in merged)
        {
            // 持ち主の分からないペットはパーティメンバーではないので行にしない。
            if (!entry.HasPlayer)
            {
                continue;
            }

            var isRegistered = entry.IsRegistered;

            var row = new DpsRow(
                Key: isRegistered ? RegisteredKey : MemberKeyPrefix + entry.Label,
                Kind: isRegistered ? DpsRowKind.Registered : DpsRowKind.Member,
                Label: entry.Label,
                Dps: entry.Dps,
                Damage: entry.Damage,
                Ratio: Ratio(entry.Dps, maxDps),
                IsRegistered: isRegistered);

            if (isRegistered)
            {
                registeredRow ??= row;
            }
            else
            {
                members.Add(row);
            }
        }

        members.Sort(static (left, right) => right.Dps.CompareTo(left.Dps));

        var averageDps = snapshot.TotalDps / partySize;
        var average = new DpsRow(
            Key: AverageKey,
            Kind: DpsRowKind.Average,
            Label: AverageLabel,
            Dps: averageDps,
            Damage: snapshot.TotalDamage / partySize,
            Ratio: Ratio(averageDps, maxDps));

        return new DpsRowSet(
            average,
            registeredRow,
            members,
            maxDps,
            snapshot.TotalDamage,
            snapshot.TotalDps,
            snapshot.DurationSeconds);
    }

    private static string DisplayName(ActorDps actor)
    {
        var name = NameNormalizer.Normalize(actor.DisplayName);
        return name.Length > 0 ? name : NameAnonymizer.UnknownLabel;
    }

    private static double Ratio(double dps, double maxDps)
    {
        if (maxDps <= 0)
        {
            return 0.0;
        }

        var ratio = dps / maxDps;
        return ratio < 0 ? 0.0 : ratio > 1 ? 1.0 : ratio;
    }

    private sealed class MergedActor
    {
        public MergedActor(string label) => Label = label;

        public string Label { get; }

        public long Damage { get; set; }

        public double Dps { get; set; }

        public bool HasPlayer { get; set; }

        public bool IsRegistered { get; set; }
    }
}
