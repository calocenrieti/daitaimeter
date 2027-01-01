using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core;

/// <summary>DPS 集計に含めるダメージイベントかを判定する。</summary>
public static class DpsDamagePolicy
{
    /// <summary>敵から受けたダメージや敵名の出来事を集計から除外する。</summary>
    public static bool ShouldInclude(CombatEvent combatEvent, string? localPlayerName)
    {
        ArgumentNullException.ThrowIfNull(combatEvent);
        if (combatEvent.Type != CombatEventType.Damage)
        {
            return true;
        }

        var source = NameNormalizer.Normalize(combatEvent.Source);
        if (source.Length == 0)
        {
            return false;
        }

        var target = NameNormalizer.Normalize(combatEvent.Target);
        if (LooksLikePlayerName(target))
        {
            return false;
        }

        var player = NameNormalizer.Normalize(localPlayerName);
        if (player.Length > 0)
        {
            if (Similarity(target, player) >= 0.5)
            {
                return false;
            }

            if (Similarity(source, player) >= 0.45)
            {
                return true;
            }
        }

        return LooksLikePlayerName(source) || PetRegistry.IsDefaultPet(combatEvent.Source);
    }

    private static double Similarity(string value, string expected)
    {
        if (value.Length == 0 || expected.Length == 0)
        {
            return 0;
        }

        return Levenshtein.Similarity(value, expected);
    }

    /// <summary>名前がラテン文字主体のプレイヤー名として見えるか。</summary>
    public static bool LooksLikePlayerName(string value)
    {
        if (value.Length == 0)
        {
            return false;
        }

        var normalized = ActorIdentity.Parse(value).Name;
        var latinLetters = 0;
        var otherLetters = 0;
        foreach (var character in normalized)
        {
            if (character is >= 'A' and <= 'Z' or >= 'a' and <= 'z')
            {
                latinLetters++;
            }
            else if (char.IsLetter(character))
            {
                otherLetters++;
            }
        }

        return latinLetters >= 3 && latinLetters >= otherLetters;
    }
}
