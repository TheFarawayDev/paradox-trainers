// Resources: exact amounts of what lies on the map, and everything that is spent like money.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static readonly string[] Resources =
        {
            "Silver", "Gold", "Steel", "Plasteel", "Uranium", "Jade", "WoodLog", "Cloth", "Synthread", "Hyperweave", "DevilstrandCloth", "Leather_Plain",
            "ComponentIndustrial", "ComponentSpacer", "Chemfuel", "Neutroamine", "MedicineHerbal", "MedicineIndustrial", "MedicineUltratech",
            "BlocksGranite", "BlocksMarble", "MealSurvivalPack", "MealFine", "MealLavish", "Pemmican", "Hay", "Luciferium", "GoJuice",
            "HemogenPack", "ArchiteCapsule", "SubcoreBasic", "SubcoreRegular", "SubcoreHigh",
            "Bioferrite", "Shard", "GravlitePanel",
        };

        private static readonly Dictionary<ThingDef, int> kept = new Dictionary<ThingDef, int>();
        private static Map keptMap;

        private static ThingDef ResourceDef(string name) => DefDatabase<ThingDef>.GetNamedSilentFail(name);

        private static ThingDef ChosenResource()
        {
            uint h = Host.Find("res_choice").Picked;
            string name = h == 0 ? null : Array.Find(Resources, r => Host.Key32(r) == h);
            return name == null ? null : ResourceDef(name);
        }

        private static int Count(ThingDef def)
        {
            int n = 0;
            foreach (Thing t in Here.listerThings.ThingsOfDef(def))
                if (!t.Position.Fogged(Here)) n += t.stackCount;
            return n;
        }

        private static void SetCount(ThingDef def, int want)
        {
            kept.Remove(def);
            int have = Count(def);
            if (want > have)
            {
                Give(def, want - have);
                return;
            }
            int drop = have - want;
            foreach (Thing t in Here.listerThings.ThingsOfDef(def).Where(x => !x.Position.Fogged(Here)).ToList())
            {
                if (drop <= 0) break;
                int n = Math.Min(drop, t.stackCount);
                drop -= n;
                if (n == t.stackCount) t.Destroy();
                else t.SplitOff(n).Destroy();
            }
        }

        private static void KeepResources()
        {
            if (!OnMap() || !Here.IsPlayerHome) return;
            if (keptMap != Here)
            {
                kept.Clear();
                keptMap = Here;
            }
            if (!Host.Every(4)) return;
            foreach (string name in Resources)
            {
                ThingDef def = ResourceDef(name);
                if (def == null) continue;
                int n = Count(def);
                foreach (Pawn p in Here.mapPawns.AllPawnsSpawned)
                {
                    if (p.Faction != Faction.OfPlayer) continue;
                    Thing carried = p.carryTracker?.CarriedThing;
                    if (carried != null && carried.def == def) n += carried.stackCount;
                    if (p.inventory != null) n += p.inventory.Count(def);
                }
                if (!kept.TryGetValue(def, out int had) || n >= had) kept[def] = n;
                else Give(def, had - n);
            }
        }

        private static void RegisterMoney()
        {
            // The ones used most have a row of their own; the list reaches all of them.
            foreach (string resource in new[] { "Silver", "Gold", "Steel", "Plasteel", "Uranium", "WoodLog", "Cloth", "ComponentIndustrial", "ComponentSpacer", "Chemfuel", "MedicineIndustrial", "MealSurvivalPack" })
            {
                string name = resource;
                Number(MONEY, "res_" + name.ToLowerInvariant(), Kind.Int, () => Count(ResourceDef(name)), v => SetCount(ResourceDef(name), (int)v),
                    () => OnMap() && ResourceDef(name) != null);
            }
            Choice(MONEY, "res_choice");
            Number(MONEY, "res_amount", Kind.Int, () => Count(ChosenResource()), v => SetCount(ChosenResource(), (int)v), () => OnMap() && ChosenResource() != null);

            Flag(MONEY, "resources_never_drop", KeepResources, on => kept.Clear());
            Flag(MONEY, "unlimited_power", null, on => DebugSettings.unlimitedPower = on);
            Flag(MONEY, "unlimited_fuel", () =>
            {
                foreach (Building b in OurBuildings())
                {
                    CompRefuelable c = b.TryGetComp<CompRefuelable>();
                    if (c != null && c.Fuel < c.Props.fuelCapacity) c.Refuel(c.Props.fuelCapacity - c.Fuel);
                }
            });
            Fixed(Flag(MONEY, "best_prices"), Who.People, 0.395f, "TradePriceImprovement");

            Button(MONEY, "trader_silver", () =>
            {
                int n = 0;
                foreach (PassingShip s in Here.passingShipManager.passingShips)
                    if (s is TradeShip ship && ship.GetDirectlyHeldThings().TryAdd(Silver(10000))) n++;
                foreach (Pawn p in Here.mapPawns.AllPawnsSpawned.ToList())
                    if (p.CanTradeNow && p.inventory != null && p.inventory.innerContainer.TryAdd(Silver(10000))) n++;
                Tell(n == 0 ? "There is no trader here right now." : "Every trader here has 10,000 more silver.", n > 0);
            }, OnMap);
            Choice(MONEY, "trader_choice");
            Button(MONEY, "call_trade_ship", () =>
            {
                TraderKindDef d = Picked<TraderKindDef>("trader_choice", "a trade ship");
                if (d == null) return;
                var ship = new TradeShip(d);
                Here.passingShipManager.AddShip(ship);
                ship.GenerateThings();
                Tell("In range: " + ship.FullTitle + ". Contact it from a comms console.");
            }, OnMap);
        }

        private static Thing Silver(int n)
        {
            Thing t = ThingMaker.MakeThing(ThingDefOf.Silver);
            t.stackCount = n;
            return t;
        }
    }
}
