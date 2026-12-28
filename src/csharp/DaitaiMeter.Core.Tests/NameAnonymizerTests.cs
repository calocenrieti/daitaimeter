using DaitaiMeter.Core;

namespace DaitaiMeter.Core.Tests;

[TestClass]
public sealed class NameAnonymizerTests
{
    [TestMethod]
    public void Resolve_AssignsLabelsInFirstSeenOrder()
    {
        var anonymizer = new NameAnonymizer();

        Assert.AreEqual("Player A", anonymizer.Resolve("Calocen Rieti"));
        Assert.AreEqual("Player B", anonymizer.Resolve("Calm Vincent"));
        Assert.AreEqual("Player C", anonymizer.Resolve("Yuki Tsukishiro"));
    }

    [TestMethod]
    public void Resolve_ReturnsSameLabelForRepeatedName()
    {
        var anonymizer = new NameAnonymizer();
        var first = anonymizer.Resolve("Calocen Rieti");

        Assert.AreEqual(first, anonymizer.Resolve("Calocen Rieti"));
        Assert.AreEqual(1, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Resolve_MergesOcrSlipAboveThreshold()
    {
        var anonymizer = new NameAnonymizer();
        var first = anonymizer.Resolve("Calocen Rieti");

        Assert.AreEqual(first, anonymizer.Resolve("Calocen Pieti"));
        Assert.AreEqual(1, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Resolve_MergesModerateOcrSlipAtSixtyFivePercent()
    {
        var anonymizer = new NameAnonymizer();
        var first = anonymizer.Resolve("Nuit Brewster");

        Assert.AreEqual(first, anonymizer.Resolve("Nuit Brew"));
        Assert.AreEqual(1, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Resolve_FallsBackToNameOnlyWhenWorldSuffixDiffers()
    {
        var anonymizer = new NameAnonymizer();
        var first = anonymizer.Resolve("Nuit Brewster@Ixion");

        Assert.AreEqual(first, anonymizer.Resolve("Nuit Brewster@Ixoin"));
        Assert.AreEqual(first, anonymizer.Resolve("Nuit Brewste"));
        Assert.AreEqual(1, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Canonicalize_ReturnsLearnedRepresentativeForAggregation()
    {
        var anonymizer = new NameAnonymizer();
        anonymizer.Canonicalize("Raven Veil@Durandal");

        Assert.AreEqual("Raven Veil@Durandal", anonymizer.Canonicalize("Raven VeilDurandal"));
        Assert.AreEqual("Raven Veil@Durandal", anonymizer.Canonicalize("Raven Veil"));
    }

    [TestMethod]
    public void Resolve_NameOnlyFallbackStillRejectsAmbiguousCandidates()
    {
        var anonymizer = new NameAnonymizer { MatchThreshold = 1.0 };
        var first = anonymizer.Resolve("Raven Aab@Ixion");
        var second = anonymizer.Resolve("Raven Aac@Ixion");
        anonymizer.MatchThreshold = NameAnonymizer.DefaultMatchThreshold;

        var ambiguous = anonymizer.Resolve("Raven Aad@OtherWorld");
        Assert.AreNotEqual(first, ambiguous);
        Assert.AreNotEqual(second, ambiguous);
    }

    [TestMethod]
    public void Resolve_DoesNotGuessBetweenAmbiguousNames()
    {
        var anonymizer = new NameAnonymizer { MatchThreshold = 1.0 };
        var first = anonymizer.Resolve("Raven Aab");
        var second = anonymizer.Resolve("Raven Aac");
        anonymizer.MatchThreshold = NameAnonymizer.DefaultMatchThreshold;
        var ambiguous = anonymizer.Resolve("Raven Aad");

        Assert.AreNotEqual(first, ambiguous);
        Assert.AreNotEqual(second, ambiguous);
        Assert.AreEqual(3, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Resolve_KeepsDifferentNamesApart()
    {
        var anonymizer = new NameAnonymizer();
        var first = anonymizer.Resolve("Calocen Rieti");
        var second = anonymizer.Resolve("Mirage Noir");

        Assert.AreNotEqual(first, second);
        Assert.AreEqual(2, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void Resolve_ReturnsUnknownLabelForEmptyName()
    {
        var anonymizer = new NameAnonymizer();

        Assert.AreEqual(NameAnonymizer.UnknownLabel, anonymizer.Resolve(null));
        Assert.AreEqual(NameAnonymizer.UnknownLabel, anonymizer.Resolve("   "));
        Assert.AreEqual(0, anonymizer.KnownNames.Count);
    }

    [TestMethod]
    public void RegisteredName_IsShownInsteadOfLabel()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };

        Assert.AreEqual("Calocen Rieti", anonymizer.Resolve("Calocen Rieti"));
        Assert.AreEqual("Player A", anonymizer.Resolve("Calm Vincent"));
    }

    [TestMethod]
    public void RegisteredName_MatchesOcrSlip()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };

        Assert.AreEqual("Calocen Rieti", anonymizer.Resolve("Calocen Pieti"));
    }

    [TestMethod]
    public void RegisteredName_DoesNotConsumeAnonymousLabel()
    {
        var anonymizer = new NameAnonymizer();
        anonymizer.Resolve("Calocen Rieti");
        anonymizer.Resolve("Calm Vincent");

        anonymizer.RegisteredName = "Calocen Rieti";

        Assert.AreEqual("Calocen Rieti", anonymizer.Resolve("Calocen Rieti"));
        Assert.AreEqual("Player A", anonymizer.Resolve("Calm Vincent"));
    }

    [TestMethod]
    public void RegisteredName_ClearedRestoresAnonymousLabels()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };
        anonymizer.Resolve("Calocen Rieti");
        anonymizer.Resolve("Calm Vincent");

        anonymizer.RegisteredName = null;

        Assert.AreEqual("Player A", anonymizer.Resolve("Calocen Rieti"));
        Assert.AreEqual("Player B", anonymizer.Resolve("Calm Vincent"));
    }

    [TestMethod]
    public void IsRegistered_AcceptsSlipAndRejectsOthers()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };

        Assert.IsTrue(anonymizer.IsRegistered("Calocen Rieti"));
        Assert.IsTrue(anonymizer.IsRegistered("Calocen Pieti"));
        Assert.IsFalse(anonymizer.IsRegistered("Mirage Noir"));
        Assert.IsFalse(anonymizer.IsRegistered(null));
    }

    [TestMethod]
    public void IsRegistered_IsFalseWhenNothingRegistered()
    {
        var anonymizer = new NameAnonymizer();

        Assert.IsFalse(anonymizer.IsRegistered("Calocen Rieti"));
    }

    [TestMethod]
    public void Reset_ForgetsNamesButKeepsRegisteredName()
    {
        var anonymizer = new NameAnonymizer { RegisteredName = "Calocen Rieti" };
        anonymizer.Resolve("Calm Vincent");

        anonymizer.Reset();

        Assert.AreEqual(0, anonymizer.KnownNames.Count);
        Assert.AreEqual("Calocen Rieti", anonymizer.RegisteredName);
        Assert.AreEqual("Player A", anonymizer.Resolve("Calm Vincent"));
    }

    [DataTestMethod]
    [DataRow(0, "Player A")]
    [DataRow(1, "Player B")]
    [DataRow(25, "Player Z")]
    [DataRow(26, "Player AA")]
    [DataRow(27, "Player AB")]
    [DataRow(51, "Player AZ")]
    [DataRow(52, "Player BA")]
    [DataRow(701, "Player ZZ")]
    [DataRow(702, "Player AAA")]
    public void LabelFor_UsesSpreadsheetStyleSuffix(int index, string expected)
    {
        Assert.AreEqual(expected, NameAnonymizer.LabelFor(index));
    }

    [TestMethod]
    public void LabelFor_RejectsNegativeIndex()
    {
        Assert.ThrowsException<ArgumentOutOfRangeException>(() => NameAnonymizer.LabelFor(-1));
    }
}
