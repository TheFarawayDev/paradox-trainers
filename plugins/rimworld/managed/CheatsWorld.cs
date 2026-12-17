// The map, the weather, the storyteller's rules and the other factions.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static Difficulty Rules => Find.Storyteller.difficulty;

        // A rule of the running storyteller. These are part of the save, like in the game's own custom difficulty.
        private static void Rule(string id, Func<float> get, Action<float> set, double scale = 100)
        {
            Number(WORLD, id, Kind.Int, () => get() * scale, v => set((float)(v / scale)), () => Find.Storyteller?.difficulty != null);
        }

        private static WeatherDef heldWeather;

        private static void RegisterWorld()
        {
            Rule("rule_threat", () => Rules.threatScale, v => Rules.threatScale = v);
            Rule("rule_crops", () => Rules.cropYieldFactor, v => Rules.cropYieldFactor = v);
            Rule("rule_mining", () => Rules.mineYieldFactor, v => Rules.mineYieldFactor = v);
            Rule("rule_butcher", () => Rules.butcherYieldFactor, v => Rules.butcherYieldFactor = v);
            Rule("rule_research", () => Rules.researchSpeedFactor, v => Rules.researchSpeedFactor = v);
            Rule("rule_quests", () => Rules.questRewardValueFactor, v => Rules.questRewardValueFactor = v);
            Rule("rule_raid_loot", () => Rules.raidLootPointsFactor, v => Rules.raidLootPointsFactor = v);
            Rule("rule_trade_loss", () => Rules.tradePriceFactorLoss, v => Rules.tradePriceFactorLoss = v);
            Rule("rule_mood", () => Rules.colonistMoodOffset, v => Rules.colonistMoodOffset = v, 1);
            Rule("rule_infection", () => Rules.playerPawnInfectionChanceFactor, v => Rules.playerPawnInfectionChanceFactor = v);
            Rule("rule_disease_gap", () => Rules.diseaseIntervalFactor, v => Rules.diseaseIntervalFactor = v);
            Rule("rule_food_poison", () => Rules.foodPoisonChanceFactor, v => Rules.foodPoisonChanceFactor = v);
            Rule("rule_manhunter", () => Rules.manhunterChanceOnDamageFactor, v => Rules.manhunterChanceOnDamageFactor = v);
            Rule("rule_infestation", () => Rules.deepDrillInfestationChanceFactor, v => Rules.deepDrillInfestationChanceFactor = v);
            Rule("rule_friendly_fire", () => Rules.friendlyFireChanceFactor, v => Rules.friendlyFireChanceFactor = v);
            Rule("rule_upkeep", () => Rules.maintenanceCostFactor, v => Rules.maintenanceCostFactor = v);
            Rule("rule_enemy_death", () => Rules.enemyDeathOnDownedChanceFactor, v => Rules.enemyDeathOnDownedChanceFactor = v);

            Flag(WORLD, "no_events", null, on => DebugSettings.enableStoryteller = !on);
            Flag(WORLD, "no_big_threats", null, on =>
            {
                DifficultyDef chosen = Find.Storyteller.difficultyDef;
                Rules.allowBigThreats = !on && (chosen.isCustom || chosen.allowBigThreats);
                Rules.allowIntroThreats = !on && (chosen.isCustom || chosen.allowIntroThreats);
            });
            Choice(WORLD, "event_choice");
            Button(WORLD, "start_event", () =>
            {
                IncidentDef d = Picked<IncidentDef>("event_choice", "an event");
                if (d == null) return;
                IIncidentTarget target = d.TargetAllowed(Here) ? (IIncidentTarget)Here : Find.World;
                IncidentParms parms = StorytellerUtility.DefaultParmsNow(d.category, target);
                parms.forced = true;
                if (!d.TargetAllowed(target) || !d.Worker.TryExecute(parms)) Tell("That event cannot happen here right now.", false);
            }, OnMap);

            Choice(WORLD, "weather_choice");
            Button(WORLD, "set_weather", () =>
            {
                WeatherDef d = Picked<WeatherDef>("weather_choice", "the weather");
                if (d == null) return;
                heldWeather = d;
                Here.weatherManager.TransitionTo(d);
            }, OnMap);
            Flag(WORLD, "freeze_weather", () =>
            {
                if (!OnMap()) return;
                if (heldWeather == null) heldWeather = Here.weatherManager.curWeather;
                if (Here.weatherManager.curWeather != heldWeather) Here.weatherManager.TransitionTo(heldWeather);
            }, on => { if (!on) heldWeather = null; });
            Choice(WORLD, "condition_choice");
            Button(WORLD, "start_condition", () =>
            {
                GameConditionDef d = Picked<GameConditionDef>("condition_choice", "a condition");
                if (d == null) return;
                Here.gameConditionManager.RegisterCondition(GameConditionMaker.MakeCondition(d, 3 * GenDate.TicksPerDay));
                Tell("For three days: " + d.label + ".");
            }, OnMap);
            Button(WORLD, "end_conditions", () =>
            {
                int n = 0;
                foreach (GameCondition c in Here.gameConditionManager.ActiveConditions.Concat(Find.World.gameConditionManager.ActiveConditions).ToList())
                {
                    c.End();
                    n++;
                }
                Tell(n == 0 ? "Nothing special is going on here." : "Conditions ended: " + n + ".", n > 0);
            }, OnMap);
            Number(WORLD, "hour", Kind.Int, () => GenLocalDate.HourOfDay(Here), v =>
            {
                int ahead = ((int)v - GenLocalDate.HourOfDay(Here) + 24) % 24;
                SkipTime(ahead * GenDate.TicksPerHour);
            }, OnMap);
            Button(WORLD, "skip_day", () => SkipTime(GenDate.TicksPerDay));
            Button(WORLD, "skip_season", () => SkipTime(GenDate.TicksPerQuadrum));

            Button(WORLD, "grow_crops", () => Grow(p => p.sown), OnMap);
            Button(WORLD, "grow_all", () => Grow(p => true), OnMap);
            Flag(WORLD, "crops_always_grown", () => { if (OnMap() && Host.Every(4)) foreach (Plant p in Plants()) if (p.sown && p.Growth < 1f) SetGrowth(p); });
            Flag(WORLD, "no_blight", () => { if (OnMap() && Host.Every(4)) foreach (Plant p in Plants()) p.Blight?.Destroy(); });
            Flag(WORLD, "no_fires", PutOutFires);
            Button(WORLD, "put_out_fires", PutOutFires, OnMap);
            Button(WORLD, "clean_map", () =>
            {
                int n = DestroyAll(Here.listerThings.ThingsInGroup(ThingRequestGroup.Filth));
                Tell("Dirt removed: " + n + ".");
            }, OnMap);
            Flag(WORLD, "always_clean", () =>
            {
                if (!OnMap() || !Host.Every(4)) return;
                DestroyAll(Here.listerFilthInHomeArea.FilthInHomeArea);
            });
            Button(WORLD, "clear_snow", () =>
            {
                foreach (IntVec3 c in Here.AllCells)
                {
                    Here.snowGrid.SetDepth(c, 0f);
                    if (Odyssey()) Here.sandGrid.SetDepth(c, 0f);
                }
            }, OnMap);
            Button(WORLD, "clear_pollution", () =>
            {
                foreach (IntVec3 c in Here.AllCells)
                    if (Here.pollutionGrid.IsPolluted(c)) Here.pollutionGrid.SetPolluted(c, false, true);
                Tell("This map is clean again.");
            }, () => Biotech() && OnMap());
            Button(WORLD, "clear_gas", () => Here.gasGrid.Debug_ClearAll(), OnMap);
            Button(WORLD, "clear_corpses", () =>
            {
                int n = DestroyAll(Here.listerThings.ThingsInGroup(ThingRequestGroup.Corpse).Where(t => t is Corpse c && c.InnerPawn.Faction != Faction.OfPlayer));
                Tell("Bodies removed: " + n + ".");
            }, OnMap);
            Button(WORLD, "clear_rubble", () =>
            {
                int n = DestroyAll(Here.listerThings.AllThings.Where(t => t.def.thingCategories != null && t.def.thingCategories.Contains(ThingCategoryDefOf.StoneChunks)
                                                                          || t.def == ThingDefOf.ChunkSlagSteel));
                Tell("Chunks removed: " + n + ".");
            }, OnMap);
            Button(WORLD, "reveal_map", () => Here.fogGrid.ClearAllFog(), OnMap);

            Flag(WORLD, "instant_mining", () => { if (OnMap()) FinishMining(); });
            Flag(WORLD, "instant_harvest", () => { if (OnMap()) FinishCutting(); });
            Flag(WORLD, "instant_deconstruct", () => { if (OnMap()) FinishRemoving(); });

            Flag(WORLD, "full_fish", () =>
            {
                if (!OnMap() || !Host.Every(8)) return;
                foreach (WaterBody w in Here.waterBodyTracker.Bodies)
                    if (w.HasFish) w.Population = w.MaxPopulation;
            }).When = Odyssey;
            Flag(WORLD, "rare_catches", null, on => DebugSettings.alwaysRareCatches = on).When = Odyssey;

            Button(WORLD, "befriend_all", () =>
            {
                foreach (Faction f in OtherFactions()) SetGoodwill(f, 100);
                Tell("Every faction that can be your ally now is.");
            });
            Button(WORLD, "end_wars", () =>
            {
                foreach (Faction f in OtherFactions())
                    if (f.HostileTo(Faction.OfPlayer)) SetGoodwill(f, 0);
                Tell("Every faction that can make peace with you has.");
            });
            Number(WORLD, "sel_goodwill", Kind.Int, () => SelFaction().PlayerGoodwill, v => SetGoodwill(SelFaction(), (int)v),
                () => SelFaction() != null && OtherFactions().Contains(SelFaction()));
            Flag(WORLD, "goodwill_never_drops", () =>
            {
                foreach (Faction f in OtherFactions())
                {
                    int now = f.PlayerGoodwill;
                    if (goodwill.TryGetValue(f, out int had) && now < had) SetGoodwill(f, had);
                    else goodwill[f] = now;
                }
            }, on => goodwill.Clear());
        }

        private static readonly Dictionary<Faction, int> goodwill = new Dictionary<Faction, int>();

        private static Faction SelFaction()
        {
            Faction f = Find.Selector.SingleSelectedThing?.Faction ?? Find.WorldSelector.SingleSelectedObject?.Faction;
            return f == Faction.OfPlayer ? null : f;
        }

        private static List<Faction> OtherFactions() =>
            Find.FactionManager.AllFactionsVisible.Where(f => !f.IsPlayer && !f.defeated && f.HasGoodwill && !f.def.permanentEnemy).ToList();

        private static void SetGoodwill(Faction f, int want)
        {
            goodwill.Remove(f);
            Faction.OfPlayer.TryAffectGoodwillWith(f, want - f.PlayerGoodwill, false, false, HistoryEventDefOf.DebugGoodwill);
        }

        private static void SkipTime(int ticks)
        {
            if (ticks > 0) Find.TickManager.DebugSetTicksGame(Find.TickManager.TicksGame + ticks);
        }

        private static List<Plant> Plants() => Here.listerThings.ThingsInGroup(ThingRequestGroup.Plant).OfType<Plant>().ToList();

        private static void SetGrowth(Plant p)
        {
            p.Growth = 1f;
            p.DirtyMapMesh(p.Map);
        }

        private static void Grow(Func<Plant, bool> which)
        {
            int n = 0;
            foreach (Plant p in Plants())
            {
                if (!which(p) || p.Growth >= 1f) continue;
                SetGrowth(p);
                n++;
            }
            Tell("Fully grown: " + n + ".");
        }

        private static void PutOutFires()
        {
            if (OnMap()) DestroyAll(Here.listerThings.ThingsInGroup(ThingRequestGroup.Fire));
        }

        private static int DestroyAll(IEnumerable<Thing> things)
        {
            int n = 0;
            foreach (Thing t in things.ToList())
            {
                if (t.Destroyed) continue;
                t.Destroy();
                n++;
            }
            return n;
        }

        private static void FinishMining()
        {
            Pawn miner = Worker;
            foreach (DesignationDef kind in new[] { DesignationDefOf.Mine, DesignationDefOf.MineVein })
                foreach (Designation d in Here.designationManager.SpawnedDesignationsOfDef(kind).ToList())
                    if (d.target.Cell.GetFirstMineable(Here) is Mineable m && !m.Destroyed) m.DestroyMined(miner);
        }

        private static void FinishCutting()
        {
            if (Worker == null) return;
            foreach (DesignationDef kind in new[] { DesignationDefOf.CutPlant, DesignationDefOf.HarvestPlant })
                foreach (Designation d in Here.designationManager.SpawnedDesignationsOfDef(kind).ToList())
                {
                    if (!(d.target.Thing is Plant p) || p.Destroyed) continue;
                    IntVec3 at = p.Position;
                    int n = p.YieldNow();
                    ThingDef product = p.def.plant.harvestedThingDef;
                    Here.designationManager.RemoveDesignation(d);
                    p.PlantCollected(Worker, kind == DesignationDefOf.CutPlant ? PlantDestructionMode.Cut : PlantDestructionMode.Chop);
                    if (product == null || n <= 0) continue;
                    Thing t = ThingMaker.MakeThing(product);
                    t.stackCount = n;
                    GenPlace.TryPlaceThing(t, at, Here, ThingPlaceMode.Near);
                }
        }

        private static void FinishRemoving()
        {
            foreach (Designation d in Here.designationManager.SpawnedDesignationsOfDef(DesignationDefOf.Deconstruct).ToList())
                if (d.target.Thing is Thing t && !t.Destroyed) t.Destroy(DestroyMode.Deconstruct);
        }
    }
}
