// The creature you selected (all of them, when you selected several).
using System;

namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        private static void RegisterCreature()
        {
            Flag(PLAYER, "keep_healthy", each: () =>
            {
                foreach (Actor a in Selected())
                {
                    if (a.getHealth() < a.getMaxHealth()) a.setHealth(a.getMaxHealth());
                    a.setMaxMana();
                    a.setMaxStamina();
                }
            });
            Flag(PLAYER, "keep_happy", run: () =>
            {
                foreach (Actor a in Selected())
                {
                    a.setMaxHappiness();
                    a.setNutrition(a.getMaxNutrition());
                }
            });

            Number(PLAYER, "health", Kind.Int, () => unit.getHealth(), v => unit.setHealth((int)v), HasUnit);
            Number(PLAYER, "level", Kind.Int, () => Hidden.Data(unit).level, v =>
            {
                Hidden.Data(unit).level = Math.Max(1, (int)v);
                Hidden.Data(unit).experience = 0;
                unit.setStatsDirty();
            }, HasUnit);
            Number(PLAYER, "age", Kind.Int, () => unit.getAge(), v =>
            {
                ActorData d = Hidden.Data(unit);
                d.age_overgrowth += Math.Max(0, (int)v) - unit.getAge();
            }, HasUnit);
            Number(PLAYER, "kills", Kind.Int, () => Hidden.Data(unit).kills, v => Hidden.Data(unit).kills = Math.Max(0, (int)v), HasUnit);
            Number(PLAYER, "happiness", Kind.Int, () => unit.getHappiness(), v => unit.setHappiness((int)v), HasUnit);
            Number(PLAYER, "mana", Kind.Int, () => unit.getMana(), v => unit.setMana((int)v, false), HasUnit);
            Number(PLAYER, "stamina", Kind.Int, () => unit.getStamina(), v => unit.setStamina((int)v, false), HasUnit);
            Number(PLAYER, "nutrition", Kind.Int, () => unit.getNutrition(), v => unit.setNutrition((int)v), HasUnit);
            Number(PLAYER, "money", Kind.Int, () => Hidden.Data(unit).money, v => Hidden.Data(unit).money = Math.Max(0, (int)v), HasUnit);
            Number(PLAYER, "loot", Kind.Int, () => Hidden.Data(unit).loot, v => Hidden.Data(unit).loot = Math.Max(0, (int)v), HasUnit);
            Number(PLAYER, "renown", Kind.Int, () => Hidden.Data(unit).renown, v => Hidden.Data(unit).renown = Math.Max(0, (int)v), HasUnit);

            Button(PLAYER, "heal_selected", () =>
            {
                foreach (Actor a in Selected())
                {
                    a.setHealth(a.getMaxHealth());
                    a.setMaxMana();
                    a.setMaxStamina();
                    a.setNutrition(a.getMaxNutrition());
                }
            }, HasUnit);
            Button(PLAYER, "level_up", () =>
            {
                foreach (Actor a in Selected())
                {
                    ActorData d = Hidden.Data(a);
                    d.level += (int)Math.Max(1, Host.Find("levels").Value);
                    d.experience = 0;
                    a.setStatsDirty();
                }
            }, HasUnit);
            Setting(PLAYER, "levels", 10, Kind.Int);
            Button(PLAYER, "make_king", MakeKing, HasUnit);
            Button(PLAYER, "make_leader", MakeLeader, HasUnit);
            Button(PLAYER, "kill_selected", SelectedUnit.killSelected, HasUnit);
        }

        // As the game does when a kingdom picks a new king.
        private static void MakeKing()
        {
            Kingdom k = unit.kingdom;
            if (k == null || !k.isCiv())
            {
                Tell("This creature is not part of a kingdom.", false);
                return;
            }
            if (unit.isKing()) return;
            if (k.hasKing()) Hidden.KingLeaves(k);
            if (unit.city != null)
            {
                unit.stopBeingWarrior();
                if (unit.isCityLeader()) unit.city.removeLeader();
            }
            if (k.hasCapital() && unit.city != k.capital) unit.joinCity(k.capital);
            k.setKing(unit);
            WorldLog.logNewKing(k);
            Tell(unit.name + " is the new ruler of " + k.name + ".");
        }

        private static void MakeLeader()
        {
            City c = unit.city;
            if (c == null)
            {
                Tell("This creature does not live in a city.", false);
                return;
            }
            if (unit.isKing())
            {
                Tell("A king cannot lead a city as well.", false);
                return;
            }
            if (c.leader == unit) return;
            unit.stopBeingWarrior();
            if (c.hasLeader()) c.removeLeader();
            c.setLeader(unit, true);
            Tell(unit.name + " leads " + c.name + " now.");
        }
    }
}
