namespace Ff14Dps.LogProcessing;

/// <summary>
/// ペットの名前から持ち主を引くための表。
/// </summary>
/// <remarks>
/// <para>
/// バトルログではペットのダメージも <c>ペット名の「アクション」…ダメージ</c> として
/// 現れる。名前だけでは持ち主が分からないため、呼び出し側が対応を登録する。
/// </para>
/// <para>
/// 持ち主が分からないペットも <see cref="RegisterUnknown"/> で登録できる。その場合
/// <see cref="DpsAggregator"/> はペットをプレイヤーと混ぜず、別の行為者として
/// <see cref="ActorDps.IsPet"/> を立てて報告する。
/// </para>
/// <para>この型は状態を持つため、スレッドセーフではない。</para>
/// </remarks>
public sealed class PetRegistry
{
    private readonly Dictionary<string, ActorIdentity?> _pets = new(StringComparer.Ordinal);

    /// <summary>登録されているペットの数。</summary>
    public int Count => _pets.Count;

    /// <summary>登録されているペットの名前。</summary>
    public IReadOnlyCollection<string> PetNames => _pets.Keys;

    /// <summary>ペットと持ち主を対応づける。</summary>
    public void Register(string petName, ActorIdentity owner)
    {
        var key = Normalize(petName);
        if (key is null)
        {
            throw new ArgumentException("The pet name must not be empty.", nameof(petName));
        }

        if (owner.IsEmpty)
        {
            throw new ArgumentException("The owner must not be empty.", nameof(owner));
        }

        _pets[key] = owner;
    }

    /// <summary>ペットと持ち主を対応づける。</summary>
    public void Register(string petName, string ownerName) => Register(petName, ActorIdentity.Parse(ownerName));

    /// <summary>ペットとして扱うが、持ち主は分からないものとして登録する。</summary>
    public void RegisterUnknown(string petName)
    {
        var key = Normalize(petName);
        if (key is null)
        {
            throw new ArgumentException("The pet name must not be empty.", nameof(petName));
        }

        _pets[key] = null;
    }

    /// <summary>分身または召喚アクションから、使用者をペットの所有者として学習する。</summary>
    public bool TryRegisterOwnerFromCast(CombatEvent combatEvent)
    {
        ArgumentNullException.ThrowIfNull(combatEvent);
        if (combatEvent.Action is null ||
            combatEvent.Type is not (
                CombatEventType.Cast or CombatEventType.Enmity or CombatEventType.BuffFade))
        {
            return false;
        }

        var ownerName = combatEvent.Type == CombatEventType.BuffFade
            ? combatEvent.Target
            : combatEvent.Source;
        if (string.IsNullOrWhiteSpace(ownerName))
        {
            return false;
        }

        string petName;
        if (string.Equals(combatEvent.Action, "分身の術", StringComparison.Ordinal))
        {
            petName = "分身";
        }
        else if (string.Equals(combatEvent.Action, "リタージー・オブ・ベル", StringComparison.Ordinal))
        {
            if (combatEvent.Type != CombatEventType.BuffFade &&
                string.Equals(ownerName, "リタージー・オブ・ベル", StringComparison.Ordinal))
            {
                return false;
            }

            Register("リタージー・オブ・ベル", ownerName);
            return true;
        }
        else if (combatEvent.Action.StartsWith("サモン・", StringComparison.Ordinal))
        {
            petName = combatEvent.Action["サモン・".Length..].Trim();
            if (petName.Length == 0)
            {
                return false;
            }
        }
        else if (string.Equals(combatEvent.Action, "影身具現", StringComparison.Ordinal))
        {
            Register("英雄の影身", ownerName);
                return true;
            }
            else if (string.Equals(combatEvent.Action, "オートマトン・クイーン", StringComparison.Ordinal))
            {
                RegisterAutomatonAliases(ownerName);
            return true;
        }
        else if (string.Equals(combatEvent.Action, "アーサリースター", StringComparison.Ordinal))
        {
            Register("アーサリースター", ownerName);
            return true;
        }
        else
        {
            return false;
        }

        Register(petName, ownerName);
        if (petName.StartsWith("タイタン", StringComparison.Ordinal))
        {
            Register("タイタン・トパーズ", ownerName);
        }
        else if (petName.StartsWith("イフリート", StringComparison.Ordinal))
        {
            Register("イフリート・ルビー", ownerName);
        }
        else if (petName.StartsWith("ガルーダ", StringComparison.Ordinal))
        {
            Register("ガルーダ・エメラルド", ownerName);
        }
        else if (petName == "バハムート")
        {
            Register("デミ・バハムート", ownerName);
        }
        else if (petName == "フェニックス")
        {
            Register("デミ・フェニックス", ownerName);
        }

        return true;
    }

    /// <summary>ペットとして登録されているか (持ち主が分からないものも含む)。</summary>
    public bool IsPet(string? petName) => Normalize(petName) is { } key && _pets.ContainsKey(key);

    /// <summary>ペットとして登録されているか。</summary>
    public bool IsPet(ActorIdentity pet) => IsPet(pet.Name);

    /// <summary>ペットの持ち主を引く。持ち主が未登録なら <see langword="false"/>。</summary>
    public bool TryGetOwner(string? petName, out ActorIdentity owner)
    {
        if (Normalize(petName) is { } key && _pets.TryGetValue(key, out var found) && found is { } resolved)
        {
            owner = resolved;
            return true;
        }

        owner = default;
        return false;
    }

    /// <summary>ペットの持ち主を引く。ワールド付きの登録を先に探す。</summary>
    public bool TryGetOwner(ActorIdentity pet, out ActorIdentity owner)
    {
        if (pet.HasWorld && TryGetOwner(pet.DisplayName, out owner))
        {
            return true;
        }

        return TryGetOwner(pet.Name, out owner);
    }

    /// <summary>登録を取り消す。</summary>
    public bool Remove(string petName) => Normalize(petName) is { } key && _pets.Remove(key);

    /// <summary>すべての登録を取り消す。</summary>
    public void Clear() => _pets.Clear();

    /// <summary>
    /// 日本語クライアントで使われる標準的なペット名を、持ち主不明として登録した表を作る。
    /// </summary>
    /// <remarks>
    /// 名前はゲームの表記に合わせた便宜的な一覧で、網羅はしていない。持ち主が
    /// 分かっている場合は <see cref="Register(string, ActorIdentity)"/> で上書きする。
    /// </remarks>
    public static PetRegistry CreateWithDefaultPets()
    {
        var registry = new PetRegistry();
        foreach (var name in DefaultPetNames)
        {
            registry.RegisterUnknown(name);
        }

        return registry;
    }

    /// <summary>標準ペット名として既知なら <see langword="true"/>。</summary>
    public static bool IsDefaultPet(string? petName)
    {
        var normalized = Normalize(petName);
        return normalized is not null && DefaultPetNames.Any(name =>
            string.Equals(name, normalized, StringComparison.Ordinal));
    }

    private void RegisterAutomatonAliases(string ownerName)
    {
        Register("オートマトン・クイーン", ownerName);
        Register("オートマトンクイーン", ownerName);
        Register("サートマトン・クイーン", ownerName);
        Register("ートマトン・クイーン", ownerName);
        Register("エスコートタレット", ownerName);
    }

    /// <summary>既定でペットとして扱う名前一覧。新しいペットを追加する場合はここへ足す。</summary>
    public static IReadOnlyList<string> DefaultPetNames { get; } =
    [
        "カーバンクル",
        "カーバンクル・ルビー",
        "カーバンクル・トパーズ",
        "カーバンクル・エメラルド",
        "イフリート・ルビー",
        "ガルーダ・エメラルド",
        "タイタン・トパーズ",
        "イフリート・エギ",
        "タイタン・エギ",
        "ガルーダ・エギ",
        "アーサリースター",
        "フェアリー",
        "エオス",
        "セレネ",
        "セラフィム",
        "オートタレット・ルーク",
        "オートタレット・ビショップ",
        "オートマトン・クイーン",
        "オートマトンクイーン",
        "サートマトン・クイーン",
        "ートマトン・クイーン",
        "オートマトン・クイーンの武器",
        "オートマトン・クイーン・ルーク",
        "オートマトン・クイーン・ビショップ",
        "リタージー・オブ・ベル",
        "分身",
        "英雄の影身",
        "デミ・バハムート",
        "デミ・フェニックス",
        "ソーラー・バハムート",
        "ソルバハムート",
        "ソーラー・フェニックス",
        "アヴァター",
    ];

    private static string? Normalize(string? petName)
    {
        var trimmed = petName?.Trim();
        return string.IsNullOrEmpty(trimmed) ? null : trimmed;
    }
}
