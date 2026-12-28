namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class PetRegistryTests
{
    [TestMethod]
    public void Register_ResolvesOwner()
    {
        var registry = new PetRegistry();
        registry.Register("カーバンクル", "A@Ultima");

        Assert.AreEqual(1, registry.Count);
        Assert.IsTrue(registry.IsPet("カーバンクル"));
        Assert.IsTrue(registry.TryGetOwner("カーバンクル", out var owner));
        Assert.AreEqual("A@Ultima", owner.DisplayName);
    }

    [TestMethod]
    public void TryRegisterOwnerFromCast_LearnsNinjaCloneOwner()
    {
        var registry = new PetRegistry();
        var learned = registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Raika Sebastier@Unicorn",
            Action = "分身の術",
        });

        Assert.IsTrue(learned);
        Assert.IsTrue(registry.TryGetOwner("分身", out var owner));
        Assert.AreEqual("Raika Sebastier@Unicorn", owner.DisplayName);
    }

    [TestMethod]
    public void TryRegisterOwnerFromCast_LearnsSummonedPetOwner()
    {
        var registry = PetRegistry.CreateWithDefaultPets();
        var learned = registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Enmity,
            Source = "Sunshine Decellat@Typhon",
            Action = "サモン・ソルバハムート",
        });

        Assert.IsTrue(learned);
        Assert.IsTrue(registry.TryGetOwner("ソルバハムート", out var owner));
        Assert.AreEqual("Sunshine Decellat@Typhon", owner.DisplayName);
    }

    [TestMethod]
    public void TryRegisterOwnerFromCast_LearnsGemSummonAndEarthlyStarOwners()
    {
        var registry = PetRegistry.CreateWithDefaultPets();

        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Enmity,
            Source = "Blanc Nont@Aegis",
            Action = "サモン・タイタンII",
        }));
        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Mi-u White@Typhon",
            Action = "アーサリースター",
        }));

        Assert.IsTrue(registry.TryGetOwner("タイタン・トパーズ", out var titanOwner));
        Assert.AreEqual("Blanc Nont@Aegis", titanOwner.DisplayName);
        Assert.IsTrue(registry.TryGetOwner("アーサリースター", out var starOwner));
        Assert.AreEqual("Mi-u White@Typhon", starOwner.DisplayName);
    }

    [TestMethod]
    public void TryRegisterOwnerFromCast_LearnsMachinistAndDarkKnightPets()
    {
        var registry = PetRegistry.CreateWithDefaultPets();

        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Nanashi Kiritumi@Ifrit",
            Action = "オートマトン・クイーン",
        }));
        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Azuki Mitarashi@Hades",
            Action = "影身具現",
        }));

        Assert.IsTrue(registry.TryGetOwner("エスコートタレット", out var turretOwner));
        Assert.AreEqual("Nanashi Kiritumi@Ifrit", turretOwner.DisplayName);
        Assert.IsTrue(registry.TryGetOwner("オートマトンクイーン", out var queenOwner));
        Assert.AreEqual("Nanashi Kiritumi@Ifrit", queenOwner.DisplayName);
        Assert.IsTrue(registry.TryGetOwner("英雄の影身", out var shadowOwner));
        Assert.AreEqual("Azuki Mitarashi@Hades", shadowOwner.DisplayName);
    }

    [TestMethod]
    public void TryRegisterOwnerFromCast_TracksLatestBellOwnerFromBuffFade()
    {
        var registry = PetRegistry.CreateWithDefaultPets();
        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "Jam Cat@Fenrir",
            Action = "リタージー・オブ・ベル",
        }));
        Assert.IsTrue(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.BuffFade,
            Target = "Stay Jj@Anima",
            Action = "リタージー・オブ・ベル",
        }));
        Assert.IsFalse(registry.TryRegisterOwnerFromCast(new CombatEvent
        {
            Type = CombatEventType.Cast,
            Source = "リタージー・オブ・ベル",
            Action = "リタージー・オブ・ベル",
        }));

        Assert.IsTrue(registry.TryGetOwner("リタージー・オブ・ベル", out var owner));
        Assert.AreEqual("Stay Jj@Anima", owner.DisplayName);
    }

    [TestMethod]
    public void RegisterUnknown_IsPetWithoutOwner()
    {
        var registry = new PetRegistry();
        registry.RegisterUnknown("カーバンクル");

        Assert.IsTrue(registry.IsPet("カーバンクル"));
        Assert.IsFalse(registry.TryGetOwner("カーバンクル", out _));
    }

    [TestMethod]
    public void IsPet_IsFalseForUnregisteredNames()
    {
        var registry = new PetRegistry();

        Assert.IsFalse(registry.IsPet("A"));
        Assert.IsFalse(registry.IsPet(null));
        Assert.IsFalse(registry.IsPet("   "));
    }

    [TestMethod]
    public void Register_RejectsEmptyNames()
    {
        var registry = new PetRegistry();

        Assert.ThrowsException<ArgumentException>(() => registry.Register("  ", "A"));
        Assert.ThrowsException<ArgumentException>(() => registry.RegisterUnknown(string.Empty));
        Assert.ThrowsException<ArgumentException>(() => registry.Register("カーバンクル", "  "));
    }

    [TestMethod]
    public void Register_OverwritesPreviousOwner()
    {
        var registry = new PetRegistry();
        registry.RegisterUnknown("カーバンクル");
        registry.Register("カーバンクル", "A");

        Assert.IsTrue(registry.TryGetOwner("カーバンクル", out var owner));
        Assert.AreEqual("A", owner.Name);
    }

    [TestMethod]
    public void TryGetOwner_PrefersWorldQualifiedRegistration()
    {
        var registry = new PetRegistry();
        registry.Register("カーバンクル", "A");
        registry.Register("カーバンクル@Ultima", "B@Ultima");

        Assert.IsTrue(registry.TryGetOwner(ActorIdentity.Parse("カーバンクル@Ultima"), out var qualified));
        Assert.AreEqual("B", qualified.Name);

        Assert.IsTrue(registry.TryGetOwner(ActorIdentity.Parse("カーバンクル@Bahamut"), out var fallback));
        Assert.AreEqual("A", fallback.Name);
    }

    [TestMethod]
    public void Remove_DropsRegistration()
    {
        var registry = new PetRegistry();
        registry.Register("カーバンクル", "A");

        Assert.IsTrue(registry.Remove("カーバンクル"));
        Assert.IsFalse(registry.Remove("カーバンクル"));
        Assert.IsFalse(registry.IsPet("カーバンクル"));
    }

    [TestMethod]
    public void Clear_DropsAllRegistrations()
    {
        var registry = PetRegistry.CreateWithDefaultPets();
        Assert.IsTrue(registry.Count > 0);

        registry.Clear();

        Assert.AreEqual(0, registry.Count);
    }

    [TestMethod]
    public void CreateWithDefaultPets_RegistersKnownPets()
    {
        var registry = PetRegistry.CreateWithDefaultPets();

        Assert.IsTrue(registry.IsPet("カーバンクル"));
        Assert.IsTrue(registry.IsPet("イフリート・エギ"));
        Assert.IsTrue(registry.IsPet("デミ・バハムート"));
        Assert.IsTrue(registry.IsPet("ソルバハムート"));
        Assert.IsFalse(registry.IsPet("A"));
        Assert.IsFalse(registry.TryGetOwner("カーバンクル", out _));
    }
}
