using Ff14Dps.LogProcessing;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class DpsDamagePolicyTests
{
    [TestMethod]
    public void ShouldInclude_RejectsIncomingDamageToLocalPlayer()
    {
        var combatEvent = Damage("オプレッサー", "Cacenie", 3074);

        Assert.IsFalse(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
    }

    [TestMethod]
    public void ShouldInclude_RejectsIncomingDamageToOtherPartyMember()
    {
        var combatEvent = Damage("Calocen Rieti", "Yukihiro Light@Gungnir", 111773);

        Assert.IsFalse(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
    }

    [TestMethod]
    public void ShouldInclude_RejectsJapaneseEnemySource()
    {
        var combatEvent = Damage("ファウスト", "オプレッサー", 14040);

        Assert.IsFalse(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
    }

    [TestMethod]
    public void ShouldInclude_KeepsOutgoingDamageFromOcrDamagedLocalName()
    {
        var combatEvent = Damage("Calcenen", "ファウスト", 15954);

        Assert.IsTrue(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
    }

    [TestMethod]
    public void ShouldInclude_KeepsOtherLatinPartyMember()
    {
        var combatEvent = Damage("Ody Baker", "ファウスト", 12000);

        Assert.IsTrue(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
    }

    [TestMethod]
    public void ShouldInclude_KeepsKnownJapanesePetDamage()
    {
        var combatEvent = Damage("オートマトン・クイーン", "ヒッポカムポス", 23751);

        Assert.IsTrue(DpsDamagePolicy.ShouldInclude(combatEvent, "Calocen Rieti"));
        Assert.IsTrue(DpsDamagePolicy.ShouldInclude(Damage("分身", "ゼロムス", 47147), "Calocen Rieti"));
        Assert.IsTrue(DpsDamagePolicy.ShouldInclude(Damage("ソルバハムート", "永遠の闇", 15008), "Calocen Rieti"));
    }

    private static CombatEvent Damage(string source, string target, long value) => new()
    {
        Type = CombatEventType.Damage,
        Source = source,
        Target = target,
        Value = value,
    };
}
