namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class ActorIdentityTests
{
    [TestMethod]
    public void Parse_SplitsNameAndWorld()
    {
        var identity = ActorIdentity.Parse("Calm Vincent@Ultima");

        Assert.AreEqual("Calm Vincent", identity.Name);
        Assert.AreEqual("Ultima", identity.World);
        Assert.IsTrue(identity.HasWorld);
        Assert.AreEqual("Calm Vincent@Ultima", identity.DisplayName);
    }

    [TestMethod]
    public void Parse_WithoutWorld_LeavesWorldNull()
    {
        var identity = ActorIdentity.Parse("Calocen Rieti");

        Assert.AreEqual("Calocen Rieti", identity.Name);
        Assert.IsNull(identity.World);
        Assert.IsFalse(identity.HasWorld);
        Assert.AreEqual("Calocen Rieti", identity.DisplayName);
    }

    [TestMethod]
    public void Parse_TrimsSurroundingWhitespace()
    {
        var identity = ActorIdentity.Parse("  A@Ultima  ");

        Assert.AreEqual("A", identity.Name);
        Assert.AreEqual("Ultima", identity.World);
    }

    [TestMethod]
    public void Parse_EmptyText_ReturnsEmptyIdentity()
    {
        Assert.IsTrue(ActorIdentity.Parse(null).IsEmpty);
        Assert.IsTrue(ActorIdentity.Parse(string.Empty).IsEmpty);
        Assert.IsTrue(ActorIdentity.Parse("   ").IsEmpty);
        Assert.IsFalse(ActorIdentity.TryParse("   ", out _));
    }

    [TestMethod]
    public void Parse_KeepsTrailingSeparatorAsPartOfName()
    {
        // 区切りの後ろが空なら、ワールドではなく名前の一部として扱う。
        var identity = ActorIdentity.Parse("A@");

        Assert.AreEqual("A@", identity.Name);
        Assert.IsNull(identity.World);
    }

    [TestMethod]
    public void Parse_KeepsLeadingSeparatorAsPartOfName()
    {
        var identity = ActorIdentity.Parse("@Ultima");

        Assert.AreEqual("@Ultima", identity.Name);
        Assert.IsNull(identity.World);
    }

    [TestMethod]
    public void Equality_SeparatesSameNameOnDifferentWorlds()
    {
        var ultima = ActorIdentity.Parse("A@Ultima");
        var bahamut = ActorIdentity.Parse("A@Bahamut");

        Assert.AreNotEqual(ultima, bahamut);
        Assert.IsTrue(ultima != bahamut);
        Assert.AreEqual(ultima, ActorIdentity.Parse("A@Ultima"));
        Assert.IsTrue(ultima == ActorIdentity.Parse("A@Ultima"));
    }

    [TestMethod]
    public void Equality_TreatsMissingWorldAsDistinct()
    {
        var withWorld = ActorIdentity.Parse("A@Ultima");
        var withoutWorld = ActorIdentity.Parse("A");

        Assert.AreNotEqual(withWorld, withoutWorld);
        Assert.AreNotEqual(withWorld.GetHashCode(), withoutWorld.GetHashCode());
    }

    [TestMethod]
    public void Constructor_NormalizesEmptyParts()
    {
        var identity = new ActorIdentity("A", "   ");

        Assert.AreEqual("A", identity.Name);
        Assert.IsNull(identity.World);
    }

    [TestMethod]
    public void ToString_ReturnsDisplayName()
    {
        Assert.AreEqual("A@Ultima", ActorIdentity.Parse("A@Ultima").ToString());
        Assert.AreEqual("A", ActorIdentity.Parse("A").ToString());
    }
}
