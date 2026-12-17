// Items: giving them, and the state of the ones that are there.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static IEnumerable<Thing> StoredGear()
        {
            foreach (Map m in Find.Maps)
            {
                if (!m.IsPlayerHome) continue;
                foreach (Thing t in m.listerThings.ThingsInGroup(ThingRequestGroup.HaulableEver).ToList())
                    if (!t.Position.Fogged(m)) yield return t;
            }
        }

        private static IEnumerable<Thing> WornGear()
        {
            foreach (Pawn p in Ours())
            {
                if (p.equipment != null) foreach (Thing t in p.equipment.AllEquipmentListForReading.ToList()) yield return t;
                if (p.apparel != null) foreach (Thing t in p.apparel.WornApparel.ToList()) yield return t;
            }
        }

        private static IEnumerable<Thing> ColonyGear() => StoredGear().Concat(WornGear());

        private static void Mend(Thing t)
        {
            if (!t.def.useHitPoints || t.HitPoints >= t.MaxHitPoints) return;
            t.HitPoints = t.MaxHitPoints;
            if (t is Building b && b.Spawned) b.Map.listerBuildingsRepairable.Notify_BuildingRepaired(b);
        }

        private static void MakeLegendary(Thing t)
        {
            CompQuality q = t.TryGetComp<CompQuality>();
            if (q != null && q.Quality != QualityCategory.Legendary) q.SetQuality(QualityCategory.Legendary, ArtGenerationContext.Colony);
        }

        private static void KeepFresh(Thing t)
        {
            CompRottable c = t.TryGetComp<CompRottable>();
            if (c != null && c.Stage == RotStage.Fresh) c.RotProgress = 0f;
        }

        private static CompQuality FirstQuality() =>
            SelectedGoods().Select(t => t.TryGetComp<CompQuality>()).FirstOrDefault(c => c != null);

        private static void RegisterItems()
        {
            Setting(ITEMS, "give_amount", 1, Kind.Int);
            Choice(ITEMS, "give_quality");
            foreach (string kind in new[] { "weapon", "apparel", "implant", "item" })
            {
                string k = kind;
                Choice(ITEMS, k + "_choice");
                Button(ITEMS, "give_" + k, () =>
                {
                    ThingDef d = Picked<ThingDef>(k + "_choice", "something");
                    if (d == null) return;
                    uint q = Host.Find("give_quality").Picked;   // 0: not chosen, then 1 for awful to 7 for legendary
                    int n = Give(d, (int)Math.Max(1, Host.Find("give_amount").Value), q == 0 ? QualityCategory.Legendary : (QualityCategory)(q - 1));
                    Tell(n > 0 ? "Delivered: " + d.label + " x" + n + "." : "There is no room to put that down.", n > 0);
                }, OnMap);
            }

            Number(ITEMS, "sel_stack", Kind.Int, () => SelectedItems().First().stackCount, v =>
            {
                Thing t = SelectedItems().First();
                t.stackCount = Math.Max(1, (int)v);
                if (t.Spawned) t.DirtyMapMesh(t.Map);
            }, () => HasItem() && SelectedItems().First().def.stackLimit > 1);
            Number(ITEMS, "sel_condition", Kind.Int, () => 100.0 * SelectedGoods().First().HitPoints / SelectedGoods().First().MaxHitPoints, v =>
            {
                foreach (Thing t in SelectedGoods().ToList()) t.HitPoints = Math.Max(1, (int)Math.Round(t.MaxHitPoints * v / 100.0));
            }, () => SelectedGoods().Any());
            Number(ITEMS, "sel_quality", Kind.Int, () => (int)FirstQuality().Quality, v =>
            {
                foreach (Thing t in SelectedGoods().ToList()) t.TryGetComp<CompQuality>()?.SetQuality((QualityCategory)(int)v, ArtGenerationContext.Colony);
            }, () => FirstQuality() != null);
            Button(ITEMS, "sel_duplicate", () => { foreach (Thing t in SelectedItems().ToList()) Duplicate(t); }, HasItem);
            Button(ITEMS, "sel_unlock", () =>
            {
                foreach (Thing t in SelectedItems().ToList()) t.TryGetComp<CompBiocodable>()?.UnCode();
                Tell("Anyone can use it now.");
            }, () => SelectedItems().Any(t => t.TryGetComp<CompBiocodable>()?.Biocoded == true));

            Flag(ITEMS, "gear_never_wears", () => { foreach (Thing t in WornGear()) Mend(t); });
            Fixed(Flag(ITEMS, "items_never_deteriorate"), Who.Anything, 0f, "DeteriorationRate");
            Flag(ITEMS, "food_never_rots", () =>
            {
                if (!Host.Every(4)) return;
                foreach (Map m in Find.Maps)
                    foreach (Thing t in m.listerThings.ThingsInGroup(ThingRequestGroup.HaulableEver)) KeepFresh(t);
                foreach (Pawn p in Ours())
                    if (p.inventory != null)
                        foreach (Thing t in p.inventory.innerContainer) KeepFresh(t);
            });
            Flag(ITEMS, "always_legendary", () => { if (Host.Every(4)) foreach (Thing t in ColonyGear()) MakeLegendary(t); });
            Flag(ITEMS, "full_shields", () =>
            {
                foreach (Thing t in WornGear())
                {
                    CompShield s = t.TryGetComp<CompShield>();
                    if (s != null && s.ShieldState == ShieldState.Active) Hidden.ShieldEnergy.SetValue(s, t.GetStatValue(StatDefOf.EnergyShieldEnergyMax));
                }
            });
            Flag(ITEMS, "unlimited_gear_uses", () =>
            {
                foreach (Thing t in WornGear())
                    if (t is ThingWithComps w)
                        foreach (ThingComp c in w.AllComps)
                            if (c is CompApparelVerbOwner_Charged v) Hidden.GearCharges.SetValue(v, v.MaxCharges);
            });
            Flag(ITEMS, "fast_crafting", null, on => DebugSettings.fastCrafting = on);
            Times(ITEMS, "bench_speed", Who.Building, "WorkTableWorkSpeedFactor", "ResearchSpeedFactor", "AssemblySpeedFactor");
            Times(ITEMS, "bench_yield", Who.Building, "WorkTableEfficiencyFactor");

            Button(ITEMS, "repair_all_items", () =>
            {
                foreach (Thing t in ColonyGear()) Mend(t);
                Tell("Every item in the colony is as good as new.");
            });
            Button(ITEMS, "all_legendary", () =>
            {
                foreach (Thing t in ColonyGear()) MakeLegendary(t);
                foreach (Building b in OurBuildings()) MakeLegendary(b);
                Tell("Everything in the colony is legendary.");
            });
            Button(ITEMS, "clean_tainted", () =>
            {
                foreach (Thing t in ColonyGear())
                    if (t is Apparel a && a.WornByCorpse) a.WornByCorpse = false;
                Tell("No clothes in the colony are tainted any more.");
            });
            Button(ITEMS, "allow_all_items", () =>
            {
                foreach (Thing t in Here.listerThings.ThingsInGroup(ThingRequestGroup.HaulableEver).ToList())
                    if (!t.Position.Fogged(Here)) t.SetForbidden(false, false);
                Tell("Colonists may use every item on this map.");
            }, OnMap);
        }

        private static void Duplicate(Thing t)
        {
            Thing source = t is MinifiedThing from && from.InnerThing != null ? from.InnerThing : t;
            Thing c = ThingMaker.MakeThing(source.def, source.Stuff);
            c.stackCount = source.stackCount;
            if (source.def.useHitPoints) c.HitPoints = source.HitPoints;
            if (source.TryGetQuality(out QualityCategory q)) c.TryGetComp<CompQuality>()?.SetQuality(q, ArtGenerationContext.Outsider);
            if (source != t) c = c.MakeMinified();
            GenPlace.TryPlaceThing(c, t.PositionHeld, t.MapHeld, ThingPlaceMode.Near);
        }
    }
}
