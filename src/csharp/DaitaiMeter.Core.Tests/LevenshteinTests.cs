using DaitaiMeter.Core;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class LevenshteinTests
{
    [TestMethod]
    public void Distance_ReturnsZeroForIdenticalStrings()
    {
        Assert.AreEqual(0, Levenshtein.Distance("Calocen Rieti", "Calocen Rieti"));
    }

    [TestMethod]
    public void Distance_CountsSingleSubstitution()
    {
        Assert.AreEqual(1, Levenshtein.Distance("Calocen Rieti", "Calocen Rietl"));
    }

    [TestMethod]
    public void Distance_HandlesEmptyStrings()
    {
        Assert.AreEqual(5, Levenshtein.Distance(string.Empty, "abcde"));
        Assert.AreEqual(5, Levenshtein.Distance("abcde", string.Empty));
        Assert.AreEqual(0, Levenshtein.Distance(string.Empty, string.Empty));
    }

    [TestMethod]
    public void Distance_IgnoresCase()
    {
        Assert.AreEqual(0, Levenshtein.Distance("Calocen", "CALOCEN"));
    }

    [TestMethod]
    public void Similarity_IsOneForIdenticalStrings()
    {
        Assert.AreEqual(1.0, Levenshtein.Similarity("Yuki Tsukishiro", "Yuki Tsukishiro"), 1e-9);
    }

    [TestMethod]
    public void Similarity_StaysAboveThresholdForOneCharacterSlip()
    {
        // 14 文字のうち 1 文字違いなので 13/14 ≒ 0.928。
        var similarity = Levenshtein.Similarity("Calocen Rieti", "Calocen Pieti");

        Assert.IsTrue(
            similarity >= NameAnonymizer.DefaultMatchThreshold,
            $"similarity was {similarity:0.###}");
    }

    [TestMethod]
    public void Similarity_DropsBelowThresholdForDifferentNames()
    {
        var similarity = Levenshtein.Similarity("Calocen Rieti", "Mirage Noir");

        Assert.IsTrue(
            similarity < NameAnonymizer.DefaultMatchThreshold,
            $"similarity was {similarity:0.###}");
    }

    [TestMethod]
    public void Similarity_IgnoresSurroundingAndRepeatedWhitespace()
    {
        Assert.AreEqual(1.0, Levenshtein.Similarity("  Calocen   Rieti ", "Calocen Rieti"), 1e-9);
    }
}
