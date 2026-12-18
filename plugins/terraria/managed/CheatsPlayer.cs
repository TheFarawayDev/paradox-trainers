// The player's own character.
using System;
using Terraria;
using Terraria.GameContent.Creative;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        // Potions whose effects Permanent Potion Buffs keeps up, by their names in Terraria.ID.BuffID.
        private static readonly string[] goodBuffs =
        {
            "Ironskin", "Regeneration", "Swiftness", "ManaRegeneration", "MagicPower", "Featherfall", "Shine", "NightOwl",
            "Archery", "Hunter", "ObsidianSkin", "Mining", "Heartreach", "Builder", "Endurance", "Lifeforce", "Rage", "Wrath",
            "Summoning", "Dangersense", "AmmoReservation", "WaterWalking", "Gills", "Flipper", "Spelunker", "Titan", "Inferno",
        };

        private static CreativePowers.GodmodePower Godmode => CreativePowerManager.Instance.GetPower<CreativePowers.GodmodePower>();

        private static void RegisterPlayer()
        {
            // The game's own god mode of Journey mode works for every character.
            Entry god = Flag(PLAYER, "god_mode");
            new Held<bool>(() => Me, o => Godmode.IsEnabledForPlayer(((Player)o).whoAmI), (o, v) => Godmode.SetEnabledState(((Player)o).whoAmI, v),
                () => god.On, v => true);
            Flag(PLAYER, "unlimited_health", each: () =>
            {
                if (!me.dead && me.statLife < me.statLifeMax2) me.statLife = me.statLifeMax2;
            });
            Flag(PLAYER, "unlimited_mana", each: () =>
            {
                if (me.statMana < me.statManaMax2) me.statMana = me.statManaMax2;
            });
            Flag(PLAYER, "unlimited_breath", each: () => me.breath = me.breathMax);
            Flag(PLAYER, "unlimited_flight", each: () =>
            {
                if (me.wingTimeMax > 0) me.wingTime = me.wingTimeMax;
                me.rocketTime = me.rocketTimeMax;
            });
            // The fall counts from where it started; it starts again every update.
            Flag(PLAYER, "no_fall_damage", each: () => me.fallStart = (int)(Hidden.Y(me) / 16f));
            Flag(PLAYER, "no_debuffs", each: () => ClearDebuffs(me));
            Flag(PLAYER, "no_potion_cooldown", each: () =>
            {
                me.potionDelay = 0;
                int sick = Id("BuffID", "PotionSickness");
                for (int i = me.buffType.Length - 1; i >= 0; i--)
                    if (me.buffType[i] == sick && sick > 0) me.DelBuff(i);
            });
            Flag(PLAYER, "instant_respawn", each: () =>
            {
                if (me.dead && me.respawnTimer > 1) me.respawnTimer = 1;
            });
            Flag(PLAYER, "permanent_buffs", run: () =>
            {
                if (me.dead) return;
                foreach (string name in goodBuffs)
                {
                    int id = Id("BuffID", name);
                    if (id <= 0) continue;
                    int at = Array.IndexOf(me.buffType, id);
                    if (at < 0 || me.buffTime[at] < 60 * 60) me.AddBuff(id, 2 * 60 * 60);
                }
            });

            Number(PLAYER, "health", Kind.Int, () => me.statLife, v => me.statLife = Math.Max(1, Math.Min(me.statLifeMax2, (int)v)), Alive);
            Number(PLAYER, "max_health", Kind.Int, () => me.statLifeMax, v => me.statLifeMax = Math.Max(100, Math.Min(500, (int)v)), Alive);
            Number(PLAYER, "mana", Kind.Int, () => me.statMana, v => me.statMana = Math.Max(0, Math.Min(me.statManaMax2, (int)v)), Alive);
            Number(PLAYER, "max_mana", Kind.Int, () => me.statManaMax, v => me.statManaMax = Math.Max(20, Math.Min(200, (int)v)), Alive);
            Number(PLAYER, "angler_quests", Kind.Int, () => me.anglerQuestsFinished, v => me.anglerQuestsFinished = Math.Max(0, (int)v));

            Button(PLAYER, "heal", () =>
            {
                me.statLife = me.statLifeMax2;
                me.statMana = me.statManaMax2;
                ClearDebuffs(me);
            }, Alive);
            Button(PLAYER, "teleport_cursor", () => Hidden.TeleportToMouse(me), Alive);
            Button(PLAYER, "teleport_home", () =>
            {
                me.RemoveAllGrapplingHooks();
                me.Spawn(PlayerSpawnContext.RecallFromItem);
            }, Alive);
            Button(PLAYER, "teleport_world_spawn", () =>
            {
                me.RemoveAllGrapplingHooks();
                me.Shellphone_Spawn();
            }, Alive);
            Button(PLAYER, "permanent_upgrades", () =>
            {
                me.statLifeMax = Math.Max(me.statLifeMax, 500);
                me.statManaMax = Math.Max(me.statManaMax, 200);
                me.extraAccessory = true;
                me.usedAegisCrystal = me.usedAegisFruit = me.usedArcaneCrystal = me.usedGalaxyPearl = me.usedGummyWorm = me.usedAmbrosia = true;
                me.ateArtisanBread = true;
                me.unlockedBiomeTorches = true;
                me.unlockedSuperCart = true;
                Tell("Every permanent upgrade is used.");
            });

            // Classic, Mediumcore and Hardcore; a Journey character stays one.
            Choice(PLAYER, "difficulty_choice", NotJourney);
            Button(PLAYER, "set_difficulty", () =>
            {
                int d = PickedOf("difficulty_choice", "classic", "mediumcore", "hardcore");
                if (d < 0) return;
                me.difficulty = (byte)d;
                Tell("The character's difficulty is changed. It is saved with the character.");
            }, NotJourney);
        }

        private static bool NotJourney() => me != null && me.difficulty != 3;

        private static void ClearDebuffs(Player p)
        {
            for (int i = p.buffType.Length - 1; i >= 0; i--)
            {
                int t = p.buffType[i];
                if (t > 0 && t < Main.debuff.Length && Main.debuff[t] && p.buffTime[i] > 0) p.DelBuff(i);
            }
        }
    }
}
