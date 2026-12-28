namespace Ff14Dps.LogProcessing;

/// <summary>
/// 行為者を一意に決める鍵。
/// </summary>
/// <remarks>
/// <para>
/// FF14 では同じ名前のキャラクターが別のワールドに存在しうる。バトルログには
/// クロスワールドの相手に <c>@ワールド名</c> が付く (<c>src/ocr/model_ids.h</c> の
/// <c>icon_server</c> が <c>@</c> を埋め込む) ので、それを分けて持つ。
/// </para>
/// <para>
/// ワールドが分からない行は <see cref="World"/> が <see langword="null"/> になり、
/// 同じ名前でもワールド付きの行為者とは別の鍵として扱う。名前からワールドを
/// 推測して寄せると別人を混ぜる危険の方が大きいため、ここでは補正しない。
/// </para>
/// </remarks>
public readonly struct ActorIdentity : IEquatable<ActorIdentity>
{
    /// <summary>名前とワールドの区切り。</summary>
    public const char WorldSeparator = '@';

    private readonly string? _name;
    private readonly string? _world;

    /// <summary>名前とワールドから作る。</summary>
    public ActorIdentity(string? name, string? world = null)
    {
        _name = Normalize(name);
        _world = Normalize(world);
    }

    /// <summary>ワールドを除いた名前。空のこともある。</summary>
    public string Name => _name ?? string.Empty;

    /// <summary>ワールド名。分からなければ <see langword="null"/>。</summary>
    public string? World => _world;

    /// <summary>ワールドが分かっているか。</summary>
    public bool HasWorld => _world is not null;

    /// <summary>名前が空か。</summary>
    public bool IsEmpty => _name is null;

    /// <summary>表示用の文字列。ワールドがあれば <c>名前@ワールド</c>。</summary>
    public string DisplayName => _world is null ? Name : Name + WorldSeparator + _world;

    /// <summary><c>名前@ワールド</c> を分解する。区切りが無ければワールドは <see langword="null"/>。</summary>
    public static ActorIdentity Parse(string? text) => TryParse(text, out var identity) ? identity : default;

    /// <summary><c>名前@ワールド</c> を分解する。</summary>
    /// <returns>名前が空でなければ <see langword="true"/>。</returns>
    public static bool TryParse(string? text, out ActorIdentity identity)
    {
        var trimmed = text?.Trim();
        if (string.IsNullOrEmpty(trimmed))
        {
            identity = default;
            return false;
        }

        // 名前にもワールドにも @ は入らないので、最後の 1 つを区切りとして扱う。
        var at = trimmed.LastIndexOf(WorldSeparator);
        if (at > 0 && at < trimmed.Length - 1)
        {
            identity = new ActorIdentity(trimmed[..at], trimmed[(at + 1)..]);
            return true;
        }

        identity = new ActorIdentity(trimmed);
        return true;
    }

    /// <inheritdoc />
    public bool Equals(ActorIdentity other) =>
        string.Equals(Name, other.Name, StringComparison.Ordinal) &&
        string.Equals(World, other.World, StringComparison.Ordinal);

    /// <inheritdoc />
    public override bool Equals(object? obj) => obj is ActorIdentity other && Equals(other);

    /// <inheritdoc />
    public override int GetHashCode() => HashCode.Combine(
        StringComparer.Ordinal.GetHashCode(Name),
        World is null ? 0 : StringComparer.Ordinal.GetHashCode(World));

    /// <inheritdoc />
    public override string ToString() => DisplayName;

    /// <summary>同じ行為者か。</summary>
    public static bool operator ==(ActorIdentity left, ActorIdentity right) => left.Equals(right);

    /// <summary>別の行為者か。</summary>
    public static bool operator !=(ActorIdentity left, ActorIdentity right) => !left.Equals(right);

    private static string? Normalize(string? value)
    {
        var trimmed = value?.Trim();
        return string.IsNullOrEmpty(trimmed) ? null : trimmed;
    }
}
