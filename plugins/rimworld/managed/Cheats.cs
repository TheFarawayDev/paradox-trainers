// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/rimworld/trainer.json.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, ITEMS = 2, UNITS = 3, WORLD = 4, GAME = 5;

        public static void Register()
        {
            RegisterPlayer();
            RegisterSelected();
            RegisterMoney();
            RegisterItems();
            RegisterUnits();
            RegisterWorld();
            RegisterGame();
        }

        // ------------------------------------------------------------ registering
        private static Entry Flag(int list, string id, Action run = null, Action<bool> switched = null)
        {
            Entry e = Host.Add(list, id, Kind.Flag);
            e.Run = run;
            e.Switched = switched;
            return e;
        }

        private static Entry Button(int list, string id, Action run, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Button);
            e.Run = run;
            e.When = when;
            return e;
        }

        private static Entry Number(int list, string id, Kind kind, Func<double> get, Action<double> set, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, kind);
            e.Get = get;
            e.Set = set;
            e.When = when;
            return e;
        }

        // A number kept here, not in the save. It goes back to its default when Paradox closes.
        private static Entry Setting(int list, string id, double value, Kind kind = Kind.Float)
        {
            Entry e = Host.Add(list, id, kind);
            e.Default = e.Value = value;
            e.Publish(value);
            return e;
        }

        private static Entry Choice(int list, string id, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Choice);
            e.When = when;
            return e;
        }

        private static void Fixed(Entry e, Who who, float amount, params string[] stats)
        {
            foreach (string s in stats) StatRules.Add(new StatRule { Source = e, Stat = s, Who = who, Amount = amount, NoLimits = true });
        }

        private static void Times(int list, string id, Who who, params string[] stats)
        {
            Entry e = Setting(list, id, 1);
            foreach (string s in stats) StatRules.Add(new StatRule { Source = e, Stat = s, Who = who, Times = true, NoLimits = true });
        }

        private static void Plus(int list, string id, Who who, params string[] stats)
        {
            Entry e = Setting(list, id, 0);
            foreach (string s in stats) StatRules.Add(new StatRule { Source = e, Stat = s, Who = who, Plus = true, NoLimits = true });
        }

        // ------------------------------------------------------------ the game
        public static void Tell(string text, bool good = true) =>
            Messages.Message("Paradox: " + text, good ? MessageTypeDefOf.TaskCompletion : MessageTypeDefOf.RejectInput, false);

        private static Map Here => Find.CurrentMap;
        private static bool OnMap() => Find.CurrentMap != null;
        private static bool Royalty() => ModsConfig.RoyaltyActive;
        private static bool Ideology() => ModsConfig.IdeologyActive;
        private static bool Biotech() => ModsConfig.BiotechActive;
        private static bool Anomaly() => ModsConfig.AnomalyActive;
        private static bool Odyssey() => ModsConfig.OdysseyActive;

        private static List<Pawn> Ours() => PawnsFinder.AllMapsCaravansAndTravellingTransporters_Alive_OfPlayerFaction.ToList();
        private static List<Pawn> People() => Ours().Where(p => p.RaceProps.Humanlike).ToList();
        private static List<Pawn> Animals() => Ours().Where(p => p.RaceProps.Animal).ToList();
        private static List<Pawn> Mechs() => Ours().Where(p => p.RaceProps.IsMechanoid).ToList();

        private static List<Pawn> Enemies() =>
            Here.mapPawns.AllPawnsSpawned.Where(p => !p.Dead && p.Faction != Faction.OfPlayer && !p.IsPrisonerOfColony && p.HostileTo(Faction.OfPlayer)).ToList();

        private static IEnumerable<Building> OurBuildings()
        {
            foreach (Map m in Find.Maps)
                foreach (Building b in m.listerBuildings.allBuildingsColonist.ToList()) yield return b;
        }

        private static Pawn Sel
        {
            get
            {
                Thing t = Find.Selector.SingleSelectedThing;
                return t as Pawn ?? (t as Corpse)?.InnerPawn;
            }
        }

        private static bool HasPawn() => Find.Selector.SingleSelectedThing is Pawn;
        private static bool HasPerson() => Find.Selector.SingleSelectedThing is Pawn p && p.RaceProps.Humanlike;
        private static bool HasCorpse() => Find.Selector.SingleSelectedThing is Corpse;
        private static bool HasItem() => SelectedItems().Any();

        private static IEnumerable<Thing> SelectedItems() =>
            Find.Selector.SelectedObjects.OfType<Thing>().Where(t => !(t is Pawn) && t.def.category == ThingCategory.Item);

        private static IEnumerable<Thing> SelectedGoods() =>
            Find.Selector.SelectedObjects.OfType<Thing>().Where(t => !(t is Pawn) && t.def.useHitPoints);

        private static Pawn Worker => Here.mapPawns.FreeColonistsSpawned.FirstOrDefault(p => !p.Downed) ?? Here.mapPawns.FreeColonists.FirstOrDefault();

        // The def a choice list points at: the list holds the hash of its name.
        private static T Picked<T>(string id, string what) where T : Def
        {
            uint h = Host.Find(id).Picked;
            if (h == 0)
            {
                Tell("Choose " + what + " first.", false);
                return null;
            }
            foreach (T d in DefDatabase<T>.AllDefsListForReading)
                if (Host.Key32(d.defName) == h) return d;
            Tell("That needs an expansion you are not playing with.", false);
            return null;
        }

        // Things go to the colony's trading spot, or to the middle of the view away from home.
        private static IntVec3 DropSpot()
        {
            IntVec3 c = Here.IsPlayerHome ? DropCellFinder.TradeDropSpot(Here) : Find.CameraDriver.MapPosition;
            return c.IsValid && c.InBounds(Here) ? c : Here.Center;
        }

        private static int Give(ThingDef def, int count, QualityCategory quality = QualityCategory.Legendary)
        {
            IntVec3 spot = DropSpot();
            int placed = 0;
            for (int stacks = 0; placed < count && stacks < 600; stacks++)
            {
                Thing t = ThingMaker.MakeThing(def, def.MadeFromStuff ? BestStuff(def) : null);
                int n = Math.Min(count - placed, Math.Max(1, def.stackLimit));
                t.stackCount = n;
                t.TryGetComp<CompQuality>()?.SetQuality(quality, ArtGenerationContext.Outsider);
                if (def.Minifiable) t = t.MakeMinified();
                if (!GenPlace.TryPlaceThing(t, spot, Here, ThingPlaceMode.Near)) break;
                placed += n;
            }
            return placed;
        }

        private static ThingDef BestStuff(ThingDef def)
        {
            foreach (string name in new[] { "Plasteel", "Hyperweave", "Steel", "Leather_Thrumbo", "Synthread" })
            {
                ThingDef s = DefDatabase<ThingDef>.GetNamedSilentFail(name);
                if (s != null && s.stuffProps != null && s.stuffProps.CanMake(def)) return s;
            }
            return GenStuff.DefaultStuffFor(def);
        }

        private static void FillNeeds(Pawn p, Func<Need, bool> which = null)
        {
            if (p.needs == null) return;
            foreach (Need n in p.needs.AllNeeds)
                if (which == null || which(n)) n.CurLevel = n.MaxLevel;
        }

        private static void FillNeed(List<Pawn> who, string defName)
        {
            foreach (Pawn p in who) FillNeeds(p, n => n.def.defName == defName);
        }

        private static bool IsDisease(Hediff h) =>
            h.def.isBad && !(h is Hediff_Injury) && !(h is Hediff_MissingPart) && !(h is Hediff_AddedPart) && !(h is Hediff_Addiction)
            && h.def != HediffDefOf.BloodLoss && (h.def.everCurableByItem || h.def.makesSickThought || h.def.tendable || h.def.chronic);

        private static void CureDiseases(Pawn p)
        {
            foreach (Hediff h in p.health.hediffSet.hediffs.Where(IsDisease).ToList()) p.health.RemoveHediff(h);
        }

        private static void HealInjuries(Pawn p, bool parts)
        {
            foreach (Hediff h in p.health.hediffSet.hediffs.ToList())
            {
                if (!p.health.hediffSet.hediffs.Contains(h)) continue;   // went with a part restored before
                if (h is Hediff_Injury || h.def == HediffDefOf.BloodLoss) p.health.RemoveHediff(h);
                else if (parts && h is Hediff_MissingPart && h.Part != null && !p.health.hediffSet.PartOrAnyAncestorHasDirectlyAddedParts(h.Part))
                    p.health.RestorePart(h.Part);
            }
        }

        private static void EndAddictions(Pawn p)
        {
            foreach (Hediff h in p.health.hediffSet.hediffs.Where(x => x is Hediff_Addiction || x.def.defName.EndsWith("Tolerance")).ToList())
                p.health.RemoveHediff(h);
        }

        // ------------------------------------------------------------ every frame, while a colony is loaded
        public static void EveryFrame()
        {
            SpeedUp();
        }
    }
}
