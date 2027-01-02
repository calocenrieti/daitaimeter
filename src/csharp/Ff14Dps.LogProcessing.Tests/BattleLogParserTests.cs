using Ff14Dps.LogProcessing;

namespace Ff14Dps.LogProcessing.Tests;

[TestClass]
public sealed class BattleLogParserTests
{
    private BattleLogParser _parser = null!;

    [TestInitialize]
    public void SetUp() => _parser = new BattleLogParser();

    [TestMethod]
    public void Parse_AutoAttackDamage_ReadsSourceTargetAndValue()
    {
        var events = _parser.Parse("Calm Vincent@Ultimaの攻撃⇒護竜アルシュベルドに[PHYS]6824ダメージ。", 1000);

        Assert.AreEqual(1, events.Count);
        var damage = events[0];
        Assert.AreEqual(CombatEventType.Damage, damage.Type);
        Assert.AreEqual("Calm Vincent@Ultima", damage.Source);
        Assert.AreEqual("護竜アルシュベルド", damage.Target);
        Assert.AreEqual("攻撃", damage.Action);
        Assert.AreEqual(6824L, damage.Value);
        Assert.AreEqual(DamageType.Physical, damage.DamageType);
        Assert.AreEqual(1000L, damage.TimestampMs);
        Assert.IsFalse(damage.IsCritical);
        Assert.IsFalse(damage.IsDirectHit);
    }

    [TestMethod]
    public void Parse_CriticalDirectHitWithBuffGain_ReturnsBothEvents()
    {
        const string line =
            "Calocen Rietiの「フェルクリーヴ」⇒クリティカル&ダイレクトヒット！護竜アルシュベルドに[PHYS]74876ダメージ。" +
            "⇒護竜アルシュベルドに[POP][BUFF]原初の鼓動」の効果。";

        var events = _parser.Parse(line, 2000);

        Assert.AreEqual(2, events.Count);

        var damage = events[0];
        Assert.AreEqual(CombatEventType.Damage, damage.Type);
        Assert.AreEqual("Calocen Rieti", damage.Source);
        Assert.AreEqual("護竜アルシュベルド", damage.Target);
        Assert.AreEqual("フェルクリーヴ", damage.Action);
        Assert.AreEqual(74876L, damage.Value);
        Assert.IsTrue(damage.IsCritical);
        Assert.IsTrue(damage.IsDirectHit);

        var buff = events[1];
        Assert.AreEqual(CombatEventType.BuffGain, buff.Type);
        Assert.AreEqual("護竜アルシュベルド", buff.Target);
        Assert.AreEqual("原初の鼓動", buff.Action);
    }

    [TestMethod]
    public void Parse_EarthlyStarDeclaration_ReturnsOwnerLearningCast()
    {
        var events = _parser.Parse(
            "Mi-u White@Typhonの「アーサリースター」⇒Mi-u White@Typhonに[POP][BUFF]星の支配者」の効果。",
            1000);

        Assert.AreEqual(2, events.Count);
        Assert.AreEqual(CombatEventType.Cast, events[0].Type);
        Assert.AreEqual("Mi-u White@Typhon", events[0].Source);
        Assert.AreEqual("アーサリースター", events[0].Action);
        Assert.AreEqual(CombatEventType.BuffGain, events[1].Type);
    }

    [TestMethod]
    public void Parse_NinjaCloneDeclaration_ReturnsOwnerLearningCast()
    {
        var events = _parser.Parse(
            "Velma Tym@Kujataの「分身の術」⇒Velma Tym@Kujataに[BUFF]分身の術」の効果。",
            1000);

        Assert.AreEqual(2, events.Count);
        Assert.AreEqual(CombatEventType.Cast, events[0].Type);
        Assert.AreEqual("Velma Tym@Kujata", events[0].Source);
        Assert.AreEqual("分身の術", events[0].Action);
        Assert.AreEqual(CombatEventType.BuffGain, events[1].Type);
    }

    [TestMethod]
    public void Parse_EnemyActionDeclarationWithoutDamage_ReturnsCast()
    {
        var declaration = _parser.ParseDetailed("ゼレニアの「明けの明星」", 1000);

        Assert.AreEqual(LogLineKind.Event, declaration.Kind);
        Assert.AreEqual(1, declaration.Events.Count);
        Assert.AreEqual(CombatEventType.Cast, declaration.Events[0].Type);
        Assert.AreEqual("ゼレニア", declaration.Events[0].Source);
        Assert.AreEqual("明けの明星", declaration.Events[0].Action);
    }

    [TestMethod]
    public void Parse_DamageWithoutSource_UsesPendingDeclaration()
    {
        var declaration = _parser.ParseDetailed("Calm Vincent@Ultimaの「壱の牙【咬創】」", 1000);
        Assert.AreEqual(LogLineKind.ActionDeclaration, declaration.Kind);
        Assert.AreEqual(0, declaration.Events.Count);

        var events = _parser.Parse("⇒護竜アルシュベルドに[PHYS]24973ダメージ。", 1100);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Calm Vincent@Ultima", events[0].Source);
        Assert.AreEqual("壱の牙【咬創】", events[0].Action);
        Assert.AreEqual("護竜アルシュベルド", events[0].Target);
    }

    [TestMethod]
    public void Parse_DamagedCastOcr_StillSuppliesPendingSource()
    {
        var declaration = _parser.ParseDetailed("calocen Rietiはイルコー号した", 1000);
        Assert.AreEqual(LogLineKind.Event, declaration.Kind);

        var events = _parser.Parse("ーダイレクトヒト！人に4312ダメージ。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("calocen Rieti", events[0].Source);
        Assert.AreEqual(4312L, events[0].Value);
    }

    [TestMethod]
    public void Parse_OcrDamagedActionDeclaration_SuppliesNextDamage()
    {
        var declaration = _parser.ParseDetailed("alocen Riei罷の」 の", 1000);
        Assert.AreEqual(LogLineKind.ActionDeclaration, declaration.Kind);

        var events = _parser.Parse("→木人に×5347ダメージ。", 1100);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("alocen Riei", events[0].Source);
        Assert.AreEqual("木人", events[0].Target);
        Assert.AreEqual(5347L, events[0].Value);
    }

    [TestMethod]
    public void Parse_DummyDamageWithoutDeclaration_UsesConfiguredFallback()
    {
        _parser.DummySourceFallback = "Calocen Rieti";

        var events = _parser.Parse("木人に×10135ダメージ。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Calocen Rieti", events[0].Source);
        Assert.AreEqual("木人", events[0].Target);
    }

    [DataTestMethod]
    [DataRow("木人にあ13671ダージ。", 13671L)]
    [DataRow("本人に35731×ー。[?]", 35731L)]
    [DataRow("効果caに529ダー。", 529L)]
    public void Parse_DamagedDamageSuffix_StillReadsValue(string text, long expected)
    {
        var events = _parser.Parse(text, 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(expected, events[0].Value);
    }

    [TestMethod]
    public void Parse_StandalonePlayerBeforeArrow_LabelsFollowingDamage()
    {
        var events = _parser.Parse("Kanade Kototuki⇒虚ろなる影に[PHYS]6535ダメージ。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Kanade Kototuki", events[0].Source);
        Assert.AreEqual("虚ろなる影", events[0].Target);
        Assert.AreEqual(6535L, events[0].Value);
    }

    [DataTestMethod]
    [DataRow("Calocen Rietiの「シュトルムヴィント」⇒クリティカル！ゼレニアに[PHYS]47625(+56%)ダメージ。", "Calocen Rieti", "シュトルムヴィント", 47625L)]
    [DataRow("Cereza Bayonetta@Tonberryの「ハードスラッシュ」⇒ゼレニアに[PHYS]20061ダメージ。", "Cereza Bayonetta@Tonberry", "ハードスラッシュ", 20061L)]
    [DataRow("Calocen Rietiの攻撃⇒ゼレニアに[PHYS]6771ダメージ。", "Calocen Rieti", "攻撃", 6771L)]
    [DataRow("Calocen Rietiの「アップヒーバル」⇒ゼレニアに[PHYS]26058ダメージ。", "Calocen Rieti", "アップヒーバル", 26058L)]
    [DataRow("Remiii Nico@Titanの「双刃旋」⇒クリティカル！ゼレニアに[PHYS]36934ダメージ。", "Remiii Nico@Titan", "双刃旋", 36934L)]
    [DataRow("Alixia Sincexis@Ramuhの「グレアガ」⇒ゼレニアに[MAG]35082ダメージ。", "Alixia Sincexis@Ramuh", "グレアガ", 35082L)]
    [DataRow("Cereza Bayonetta@Tonberryの「ソウルイーター」⇒ゼレニアに[PHYS]31171(+45%)ダメージ。", "Cereza Bayonetta@Tonberry", "ソウルイーター", 31171L)]
    [DataRow("Calocen Rietiの「メイム」⇒ゼレニアに[PHYS]21827(+44%)ダメージ。", "Calocen Rieti", "メイム", 21827L)]
    [DataRow("Spring Venus@Atomosの「アンブラルインパルス」⇒ゼレニアに[MAG]76385ダメージ。", "Spring Venus@Atomos", "アンブラルインパルス", 76385L)]
    [DataRow("Remiiii Nicoa@Titanの「毒盛の術」⇒クリティカル＆ダイレクトヒット！ゼレニアに[PHYS]71617ダメージ。⇒ゼレニアに「[DEBUFF]毒盛の術」の効果。", "Remiiii Nicoa@Titan", "毒盛の術", 71617L)]
    [DataRow("Cereza Bayonetta@Tonberryの「ソルト・アンド・ダーク」⇒クリティカル!ゼレニアに[MAG]52861ダメージ。", "Cereza Bayonetta@Tonberry", "ソルト・アンド・ダーク", 52861L)]
    [DataRow("Yuu Satsukit@Asuraの「極炎法」⇒ゼレニアに[MAG]29725ダメージ。", "Yuu Satsukit@Asura", "極炎法", 29725L)]
    [DataRow("Remiiii Nico@Titanの「六道輪廻」⇒クリティカル！ゼレニアに[MAG]46530ダメージ。", "Remiiii Nico@Titan", "六道輪廻", 46530L)]
    [DataRow("分身の「風断ち」⇒ゼレニアに[PHYS]11029ダメージ。", "分身", "風断ち", 11029L)]
    [DataRow("Cereza Bayonetta@Tonberryの攻撃⇒ゼレニアに[PHYS]6362ダメージ。", "Cereza Bayonetta@Tonberry", "攻撃", 6362L)]
    [DataRow("Calocen Rietiの「シュトルムヴィント」⇒ゼレニアに[PHYS]32698(+56%)ダメージ。", "Calocen Rieti", "シュトルムヴィント", 32698L)]
    [DataRow("Remiiii Nicot@Titanの攻撃⇒ゼレニアに[PHYS]6138ダメージ。", "Remiiii Nicot@Titan", "攻撃", 6138L)]
    [DataRow("Spring Venus@Atomosの「アストラルインパルス」⇒クリティカル&ダイレクトヒット!ゼレニアに[MAG]94800ダメージ。", "Spring Venus@Atomos", "アストラルインパルス", 94800L)]
    [DataRow("Seturen Forest@Beliasの「ヴァルストーン」⇒クリティカル&ダイレクトヒット!ゼレニアに[MAG]76471ダメージ", "Seturen Forest@Belias", "ヴァルストーン", 76471L)]
    [DataRow("Calocen Rietiの「シュトルムヴィント」⇒ゼレニアに[PHYS]31690(+56%)ダメージ。", "Calocen Rieti", "シュトルムヴィント", 31690L)]
    [DataRow("Nyasusi Pt@Hadesの「極炎法」⇒ヒッポカムポスに[MAG]11986ダメージ。", "Nyasusi Pt@Hades", "極炎法", 11986L)]
    [DataRow("Calocen Rietiの「フェルクリーヴ」⇒クリティカル&ダイレクトヒット!ヒッポカムポスに[PHYS]30767ダメージ。", "Calocen Rieti", "フェルクリーヴ", 30767L)]
    [DataRow("Phyllo Lo@Atomosの攻撃⇒クリティカル＆ダイレクトヒット！ゼレニアに[PHYS]16348ダメージ。", "Phyllo Lo@Atomos", "攻撃", 16348L)]
    [DataRow("Nuit Brewster@Ixionの攻撃⇒クリティカル＆ダイレクトヒット！ヒッポカムポスに[PHYS]4328ダメージ。", "Nuit Brewster@Ixion", "攻撃", 4328L)]
    [DataRow("Meena Dalamiq@Yojimboの攻撃⇒ダイレクトヒット！ヒッポカムポスに[PHYS]4098ダメージ", "Meena Dalamiq@Yojimbo", "攻撃", 4098L)]
    [DataRow("Raven Veil@Durandalの「飛蛇の尾」⇒クリティカル＆ダイレクトヒット！ヒッポカムポスに[PHYS]47435ダメージ。⇒", "Raven Veil@Durandal", "飛蛇の尾", 47435L)]
    [DataRow("Raven Veil@Durandalの「飛蛇の尾」⇒ヒッポカムポスに[PHYS]23142ダメージNuit Brewster@Ixionの攻撃⇒クリティカル＆ダイレクトヒット！ヒッポカムポスに[PHYS]4328ダメージ。Nyasusi Pt@Hadesは「極炎法」を唱えた。", "Nuit Brewster@Ixion", "攻撃", 4328L)]
    [DataRow("Meena Dalamiq@Yojimboの攻撃⇒ダイレクトヒット！ヒッポカムポスに[PHYS]4098ダメージCalocen Rietiの「原初の解放」が切れた。", "Meena Dalamiq@Yojimbo", "攻撃", 4098L)]
    [DataRow("Ddd Nine@Fenrirの攻撃⇒クリティカル！ヒッポカムポスに[PHYS]2923ダメージMa- Deco@Hadesは「グレアガ」を唱えた。", "Ddd Nine@Fenrir", "攻撃", 2923L)]
    [DataRow("Nyasusi Pt@Hadesの「極炎法」⇒Nyasusi Pt@Hadesは22304Hヒッポカムポスに[PHYS]3688ダメージ。", "Nyasusi Pt@Hades", "極炎法", 3688L)]
    [DataRow("Nuit Brewster@Ixionの「ガウスラウンド」⇒ヒッポカムポスに[PHYS]4725ダメージNyasusi Pt@Hadesは「極炎法」を唱えた。", "Nuit Brewster@Ixion", "ガウスラウンド", 4725L)]
    [DataRow("Nuit Brewster@Ixionの「ガウスラウンド」⇒ヒッポカムポスに[PHYS]4725ダメージ", "Nuit Brewster@Ixion", "ガウスラウンド", 4725L)]
    [DataRow("Fore Aegis@Carbuncleの攻撃⇒ダイレクトヒット!ヒッポカムポスに[PHYS]3149ダメージ。", "Fore Aegis@Carbuncle", "攻撃", 3149L)]
    public void Parse_ReplayBurstRows_KeepSourceActionAndValue(string text, string source, string action, long value)
    {
        var events = _parser.Parse(text, 162_000)
            .Where(combatEvent => combatEvent.Type == CombatEventType.Damage && combatEvent.Value == value)
            .ToList();

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(source, events[0].Source);
        Assert.AreEqual(action, events[0].Action);
        Assert.AreEqual(value, events[0].Value);
    }

    [TestMethod]
    public void Parse_RecoversMixedActionAndPlayerSuffix()
    {
        var events = _parser.Parse(
            "フリティカル&ヒッポカムポスFore Aegis@Carbuncleの攻撃⇒ヒッポカムポスに[PHYS]47435ダメージ。",
            161_000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Fore Aegis@Carbuncle", events[0].Source);
        Assert.AreEqual("ヒッポカムポス", events[0].Target);
        Assert.AreEqual("攻撃", events[0].Action);

        var mixedAction = _parser.Parse(
            "Nuit Brewster@Ixionの攻撃⇒ヒッポカムポスに[PHYS]100ダメージ。Ma- Deco@Hadesの「グレアガ」が切れた。",
            162_000);
        Assert.AreEqual("攻撃", mixedAction[0].Action);
    }

    [TestMethod]
    public void Parse_RecoversDummyTargetFromMixedHealPrefix()
    {
        var events = _parser.Parse(
            "Nyasusi Pt@Hadesの「極炎法」⇒Nyasusi Pt@Hadesは22304Hヒッポカムポスに[PHYS]3688ダメージ。",
            120_000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("ヒッポカムポス", events[0].Target);

        var critical = _parser.Parse(
            "Calocen Rietiの攻撃⇒フリティカル&ヒッポカムポスに[PHYS]18047ダメージ。",
            121_000);
        Assert.AreEqual("ヒッポカムポス", critical[0].Target);
    }

    [TestMethod]
    public void Parse_PendingDeclaration_ExpiresAfterLifetime()
    {
        _parser.ParseDetailed("Calm Vincent@Ultimaの「壱の牙【咬創】」", 1000);

        var events = _parser.Parse(
            "⇒護竜アルシュベルドに[PHYS]100ダメージ。",
            1000 + BattleLogParser.PendingLifetimeMs + 1);

        Assert.AreEqual(1, events.Count);
        Assert.IsNull(events[0].Source);
        Assert.IsNull(events[0].Action);
    }

    [TestMethod]
    public void Parse_DamageWithoutTarget_LeavesTargetNull()
    {
        _parser.ParseDetailed("Calm Vincent@Ultimaの攻撃", 1000);

        var events = _parser.Parse("7014ダメージ。", 1100);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Calm Vincent@Ultima", events[0].Source);
        Assert.AreEqual(7014L, events[0].Value);
        Assert.IsNull(events[0].Target);
    }

    [TestMethod]
    public void Parse_DamageWithoutTarget_UsesRecentKnownTarget()
    {
        _parser.ParseDetailed("Calm Vincent@Ultimaの「技」⇒ヒッポカムポスに[PHYS]100ダメージ。", 1000);
        _parser.ParseDetailed("ヒッポカムポスの攻撃⇒Pota Nya@Valeforはブロックした！[PHYS]10ダメージ。", 1100);
        _parser.ParseDetailed("Calm Vincent@Ultimaの攻撃", 1150);

        var events = _parser.Parse("7014ダメージ。", 1200);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("ヒッポカムポス", events[0].Target);

        _parser.ParseDetailed("Calm Vincent@Ultimaの「技」⇒ヒッポカムポスに[PHYS]200ダメージ。", 1300);
        var shortTarget = _parser.Parse("Calm Vincent@Ultimaの攻撃⇒。スに[PHYS]4838ダメージ。", 1400);
        Assert.AreEqual("ヒッポカムポス", shortTarget[0].Target);

        var boss = _parser.Parse("Mila Falala@Ultimaの攻撃⇒テミスに[PHYS]3118ダメージ。", 1500);
        Assert.AreEqual("テミス", boss[0].Target);
    }

    [TestMethod]
    public void Parse_DamageWithModifier_ReadsPercent()
    {
        var events = _parser.Parse("Calm Vincent@Ultimaの「参の牙【側撃】」⇒Rey Quadrifoglio40488(+48%)ダメージ。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Rey Quadrifoglio", events[0].Target);
        Assert.AreEqual(40488L, events[0].Value);
        Assert.AreEqual(48, events[0].ModifierPercent);
    }

    [TestMethod]
    public void Parse_ParriedDamage_ReadsTargetFromParticle()
    {
        _parser.ParseDetailed("Calm Vincent@Ramuhの「エウクラシア」", 1000);

        var events = _parser.Parse("⇒Ody Baker@Ifritは受け流した！[PHYS]7705(-15%)ダメージ。", 1100);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual("Calm Vincent@Ramuh", events[0].Source);
        Assert.AreEqual("Ody Baker@Ifrit", events[0].Target);
        Assert.IsTrue(events[0].IsParried);
        Assert.AreEqual(-15, events[0].ModifierPercent);
    }

    [TestMethod]
    public void Parse_HealWithSplitHpToken_NormalizesToHp()
    {
        var events = _parser.Parse("⇒Calocen Rietilは29113H P回復。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Heal, events[0].Type);
        Assert.AreEqual("Calocen Rietil", events[0].Source);
        Assert.AreEqual(29113L, events[0].Value);
        Assert.AreEqual(HealResource.Hp, events[0].Resource);
    }

    [TestMethod]
    public void Parse_HealWithAction_ReadsActionName()
    {
        var events = _parser.Parse("Ody Baker@Ifritは「カルディア」により13957HP回復。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Heal, events[0].Type);
        Assert.AreEqual("Ody Baker@Ifrit", events[0].Source);
        Assert.AreEqual("カルディア", events[0].Action);
        Assert.AreEqual(13957L, events[0].Value);
    }

    [TestMethod]
    public void Parse_HealWithOcrDamagedVerb_StillParses()
    {
        var events = _parser.Parse("Ody Baker@Ifritは「カルディア」により13957HP回後", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Heal, events[0].Type);
        Assert.AreEqual(13957L, events[0].Value);
    }

    [TestMethod]
    public void Parse_MpHeal_ReadsMpResource()
    {
        var events = _parser.Parse("⇒Rmir Vincent@Ultimaは500MP回復。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(HealResource.Mp, events[0].Resource);
        Assert.AreEqual(500L, events[0].Value);
    }

    [TestMethod]
    public void Parse_BuffGainWithDuplicatedParticle_ReadsTarget()
    {
        var events = _parser.Parse("⇒Sasimi Shiro@Ramuhにに「[POP][BUFF]インドゥルゲンティア」の効果。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.BuffGain, events[0].Type);
        Assert.AreEqual("Sasimi Shiro@Ramuh", events[0].Target);
        Assert.AreEqual("インドゥルゲンティア", events[0].Action);
    }

    [TestMethod]
    public void Parse_BuffGainWithoutOpeningQuote_UsesIconToken()
    {
        var events = _parser.Parse("⇒Ody Baker@Ifrit(c[POP][BUFF]シアリングライト」の効果。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.BuffGain, events[0].Type);
        Assert.AreEqual("シアリングライト", events[0].Action);
        StringAssert.StartsWith(events[0].Target, "Ody Baker@Ifrit");
    }

    [TestMethod]
    public void Parse_BuffFade_ReadsTargetAndBuff()
    {
        var events = _parser.Parse("Calocen Rietiの「[POP][DEBUFF]被魔法ダメージ増加」が切れた。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.BuffFade, events[0].Type);
        Assert.AreEqual("Calocen Rieti", events[0].Target);
        Assert.AreEqual("被魔法ダメージ増加", events[0].Action);
    }

    [TestMethod]
    public void Parse_BuffFadeWithoutDelimiter_UsesIconToken()
    {
        var events = _parser.Parse("Samu-nyan Jaro[POP][BUFF]原初の混沌」が切れた。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.BuffFade, events[0].Type);
        Assert.AreEqual("Samu-nyan Jaro", events[0].Target);
        Assert.AreEqual("原初の混沌", events[0].Action);
    }

    [TestMethod]
    public void Parse_Cast_ReadsSourceAndAction()
    {
        var events = _parser.Parse("Nona Mona@Bahamutは「ルインガ」を唱えた。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Cast, events[0].Type);
        Assert.AreEqual("Nona Mona@Bahamut", events[0].Source);
        Assert.AreEqual("ルインガ", events[0].Action);
    }

    [TestMethod]
    public void Parse_Preparation_ReadsSourceAndAction()
    {
        var events = _parser.Parse("エヌオーは「無の活性」の構え。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Preparation, events[0].Type);
        Assert.AreEqual("エヌオー", events[0].Source);
        Assert.AreEqual("無の活性", events[0].Action);
    }

    [TestMethod]
    public void Parse_SourceLessPreparation_StillReadsAction()
    {
        var events = _parser.Parse("「[POP][BUFF]零の型」の構え。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.Preparation, events[0].Type);
        Assert.IsNull(events[0].Source);
        Assert.AreEqual("零の型", events[0].Action);
    }

    [TestMethod]
    public void Parse_CastInterrupted_ReadsSourceAndAction()
    {
        var events = _parser.Parse("Nona Mona@Bahamutは「フレアスター」の詠唱を中断した。", 1000);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(CombatEventType.CastInterrupted, events[0].Type);
        Assert.AreEqual("Nona Mona@Bahamut", events[0].Source);
        Assert.AreEqual("フレアスター", events[0].Action);
    }

    [TestMethod]
    public void Parse_Enmity_ReadsTarget()
    {
        var events = _parser.Parse("Rey Quadrifoglio@Tiamatの「サモン・フェニックス」⇒護竜アルシュベルドの敵視をアップ。", 1000);

        Assert.AreEqual(2, events.Count);
        Assert.AreEqual(CombatEventType.Cast, events[0].Type);
        Assert.AreEqual("Rey Quadrifoglio@Tiamat", events[0].Source);
        Assert.AreEqual("サモン・フェニックス", events[0].Action);
        Assert.AreEqual(CombatEventType.Enmity, events[1].Type);
        Assert.AreEqual("Rey Quadrifoglio@Tiamat", events[1].Source);
        Assert.AreEqual("護竜アルシュベルド", events[1].Target);
        Assert.AreEqual("サモン・フェニックス", events[1].Action);
    }

    [TestMethod]
    public void Parse_ConcatenatedDamage_UsesLastExplicitSource()
    {
        var events = _parser.Parse(
            "Nanashi Kiritumi@Ifritの[POP][BUFF]実行可」が切れた。" +
            "Calocen Rietiの「ヘヴィスウィング」⇒クリティカル！グラシャラボラスに[PHYS]23346ダメージ。",
            1000);

        var damage = events.Single(x => x.Type == CombatEventType.Damage);
        Assert.AreEqual("Calocen Rieti", damage.Source);
        Assert.AreEqual("ヘヴィスウィング", damage.Action);
        Assert.AreEqual(23346L, damage.Value);

        var autoAttack = _parser.Parse(
            "Nanashi Kiritumi@Ifritの「チェックメイト」Calocen Rietiの攻撃⇒グラシャラボラスに[PHYS]6233ダメージ。",
            2000)[0];
        Assert.AreEqual("Calocen Rieti", autoAttack.Source);
        Assert.AreEqual("攻撃", autoAttack.Action);
        Assert.AreEqual(6233L, autoAttack.Value);
    }

    [TestMethod]
    public void Parse_MixedOcrPlayerName_UsesPreviousMatchingDeclaration()
    {
        _parser.Parse("Ren Aquamarine@Tiamatの「ソニックブーム」", 1000);
        Assert.AreEqual("Ren Aquamarine@Tiamat", _parser.PendingSource);
        Assert.AreEqual("ソニックブーム", _parser.PendingAction);
        _parser.Parse("Kanikani Crab@Ridillの「怒髪天」", 1500);

        var damage = _parser.Parse(
            "Ren A 7:ミスターチルドレンの「ソニックブーム」⇒ハーデスに[MAG]6356ダメージ。",
            2000)[0];

        Assert.AreEqual("Ren Aquamarine@Tiamat", damage.Source);
        Assert.AreEqual("ソニックブーム", damage.Action);
        Assert.AreEqual(6356L, damage.Value);
    }

    [TestMethod]
    public void Parse_UnparsableLine_ReportsUnparsed()
    {
        var result = _parser.ParseDetailed("Doy OundrifoalicTiamatM F[?]", 1000);

        Assert.AreEqual(LogLineKind.Unparsed, result.Kind);
        Assert.AreEqual(0, result.Events.Count);
        Assert.AreEqual(1, _parser.UnparsedCount);
    }

    [TestMethod]
    public void Parse_EmptyLine_ReportsEmpty()
    {
        var result = _parser.ParseDetailed("   ", 1000);

        Assert.AreEqual(LogLineKind.Empty, result.Kind);
        Assert.AreEqual(0, result.Events.Count);
    }

    [TestMethod]
    public void Parse_DamageTypeFallsBackToRecordValue()
    {
        var events = _parser.Parse("護竜アルシュベルドに100ダメージ。", 0, recordDamageType: 2);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(DamageType.Magical, events[0].DamageType);
    }

    [TestMethod]
    public void Parse_SpecialDamageToken_ReadsSpecial()
    {
        var events = _parser.Parse("護竜アルシュベルドに[SPEC]100ダメージ。", 0);

        Assert.AreEqual(1, events.Count);
        Assert.AreEqual(DamageType.Special, events[0].DamageType);
    }

    [TestMethod]
    public void Parse_UncertainRecord_PropagatesNotes()
    {
        var record = new LogRecord
        {
            Text = "護竜アルシュベルドに[PHYS]100ダメージ。",
            CaptureTimeMs = 500,
            FirstSeenMs = 325,
            DamageType = 1,
            Uncertain = true,
            Notes = new[] { "ambiguous_wrap" },
        };

        var events = _parser.Parse(record);

        Assert.AreEqual(1, events.Count);
        Assert.IsTrue(events[0].Uncertain);
        CollectionAssert.AreEqual(new[] { "ambiguous_wrap" }, events[0].Notes.ToArray());
        Assert.AreEqual(325L, events[0].TimestampMs);
    }

    [TestMethod]
    public void Reset_ClearsPendingAndCounters()
    {
        _parser.ParseDetailed("Calm Vincent@Ultimaの「壱の牙【咬創】」", 1000);
        _parser.ParseDetailed("Doy OundrifoalicTiamatM F[?]", 1000);

        _parser.Reset();

        Assert.IsNull(_parser.PendingSource);
        Assert.IsNull(_parser.PendingAction);
        Assert.AreEqual(0, _parser.ActionDeclarationCount);
        Assert.AreEqual(0, _parser.UnparsedCount);
    }
}