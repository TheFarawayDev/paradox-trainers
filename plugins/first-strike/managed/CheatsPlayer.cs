// Your own countries, research and rockets.
using System.Collections.Generic;
using Blindflug.Ability;
using Blindflug.Countries;
using Blindflug.Expanding;
using Blindflug.GameActions;
using Blindflug.Nations;
using Blindflug.Research;
using Blindflug.Research.Data;
using Blindflug.Rockets;

namespace ParadoxFirstStrike
{
    internal static partial class Cheats
    {
        private static void RegisterPlayer()
        {
            Flag(PLAYER, "countries_safe");
            new Shield(() => Host.IsOn("countries_safe"), () => Host.IsOn("one_hit"));
            Button(PLAYER, "repair", Repair);
            Button(PLAYER, "claim_free", ClaimFree);
            Flag(PLAYER, "fast_expand", each: () => FinishMine(GameActionType.Expand));
            Button(PLAYER, "unlock_research", UnlockResearch);
            Flag(PLAYER, "fast_research", each: () => FinishMine(GameActionType.Research));
        }

        private static void Repair()
        {
            foreach (INation n in MyNations())
            {
                Finish(n.Country.StunAction);
                n.Country.HitPoints = n.Country.MaxHitPoints;
            }
        }

        private static void ClaimFree()
        {
            var taken = new HashSet<int>();
            foreach (INation n in All<INation>()) taken.Add(n.GraphId);
            var free = new List<int>();
            foreach (ICountry c in All<ICountry>())
                if (!taken.Contains(c.GraphId)) free.Add(c.GraphId);
            // The game leaves out what a dirty bomb has made useless.
            Get<IExpansionController>().ConquerMultipleImmediate(free, MyId);
        }

        private static void UnlockResearch()
        {
            var controller = Get<IResearchController>();
            foreach (ISuperpowerResearch r in new List<ISuperpowerResearch>(All<ISuperpowerResearch>()))
            {
                if (r.SuperpowerId != MyId) continue;
                foreach (ResearchTreeNode node in new List<ResearchTreeNode>(r.Subjects.Nodes))
                    if (!node.IsResearched.Value) controller.FinishResearch(MyId, node.Id);
            }
        }

        private static void RegisterUnits()
        {
            Flag(UNITS, "fast_build", each: () => FinishMine(GameActionType.Construct | GameActionType.Deconstruct));
            Flag(UNITS, "endless_rockets", run: Refill);
            Number(UNITS, "silo_size", Kind.Int, () => mine.SiloCapacity, v => mine.Effects.Set("SiloCapacity", (int)v));
            Number(UNITS, "rocket_speed", Kind.Float, () => mine.Effects.Get<float>("RocketSpeedMultiplier"),
                v => mine.Effects.Set("RocketSpeedMultiplier", (float)v));
            Flag(UNITS, "no_cooldown", each: EndCooldowns);
            Flag(UNITS, "abilities_ready", each: () =>
            {
                foreach (IGameAction a in AbilityJobs()) Finish(a);
            });
        }

        private static void FinishMine(GameActionType kinds)
        {
            List<IGameAction> abilities = null;
            List<IGameAction> found = null;
            foreach (IGameAction a in All<IGameAction>())
            {
                if (a.Owner != MyId || (a.Type & kinds) == 0 || a.IsParent) continue;
                // A superweapon that loads counts as building too, but it has a cheat of its own.
                abilities = abilities ?? AbilityJobs();
                if (abilities.Contains(a)) continue;
                found = found ?? new List<IGameAction>();
                found.Add(a);
            }
            if (found != null)
                foreach (IGameAction a in found) Finish(a);
        }

        // What the special abilities are waiting for, apart from their research.
        private static List<IGameAction> AbilityJobs()
        {
            var list = new List<IGameAction>();
            var a = mine.Abilities;
            if (a == null) return list;
            foreach (IAbility ability in new[] { a.Scan, a.Superweapon1, a.Superweapon2, a.DefenseBuildup })
            {
                IGameAction job = ability?.Cooldown;
                if (job != null && (job.Type & GameActionType.Research) == 0) list.Add(job);
            }
            return list;
        }

        private static void EndCooldowns()
        {
            const GameActionType pause = GameActionType.Attack | GameActionType.Defend | GameActionType.Cooldown;
            foreach (INation n in MyNations())
                if (n.Activity != null && (n.Activity.Type & pause) != 0) Finish(n.Activity);
        }

        // ------------------------------------------------------------ rockets that come back
        private static readonly Dictionary<int, int[]> stock = new Dictionary<int, int[]>();
        private static int stockOwner = -1;
        private static object stockMatch;

        // Every country gets back what it fired. What you build or take down yourself counts as the new stock.
        private static void Refill()
        {
            if (!ReferenceEquals(stockMatch, session) || stockOwner != MyId)
            {
                stock.Clear();
                stockMatch = session;
                stockOwner = MyId;
            }
            var seen = new HashSet<int>();
            foreach (INation n in MyNations())
            {
                seen.Add(n.GraphId);
                Silo[] silos = n.Silos.SiloArray;
                bool known = stock.TryGetValue(n.GraphId, out int[] had) && had.Length == silos.Length;
                if (!known) stock[n.GraphId] = had = new int[silos.Length];
                bool less = n.Activity != null && (n.Activity.Type & GameActionType.Deconstruct) != 0;
                for (int i = 0; i < silos.Length; i++)
                {
                    int now = silos[i].ReadyCount, room = n.SiloCapacity - n.Silos.Count;
                    if (known && !less && now < had[i] && room > 0)
                        silos[i].ReadyCount = now = now + System.Math.Min(room, had[i] - now);
                    if (!known || less || now > had[i]) had[i] = now;
                }
            }
            foreach (int gone in new List<int>(stock.Keys))
                if (!seen.Contains(gone)) stock.Remove(gone);
        }
    }
}
