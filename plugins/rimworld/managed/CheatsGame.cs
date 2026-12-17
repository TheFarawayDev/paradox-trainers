// Time, building, research, beliefs and the game's own switches.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static Entry extraSpeed;
        private static double owed;
        private static int lastTick = -1;

        private static void RegisterGame()
        {
            extraSpeed = Setting(GAME, "game_speed", 1);
            Flag(GAME, "never_slow_down", null, on => DebugViewSettings.neverForceNormalSpeed = on);

            Flag(GAME, "free_building", null, on => DebugSettings.godMode = on);
            Flag(GAME, "instant_building", FinishBuildings);
            Button(GAME, "finish_buildings", () =>
            {
                FinishBuildings();
                Tell("Everything you ordered on this map is built.");
            }, OnMap);

            Button(GAME, "finish_research", () =>
            {
                ResearchProjectDef d = Find.ResearchManager.GetProject();
                if (d == null)
                {
                    Tell("No research project is selected.", false);
                    return;
                }
                Find.ResearchManager.FinishProject(d, false, null, false);
                Tell("Finished: " + d.label + ".");
            });
            Choice(GAME, "research_choice");
            Button(GAME, "finish_chosen_research", () =>
            {
                ResearchProjectDef d = Picked<ResearchProjectDef>("research_choice", "a research project");
                if (d == null) return;
                FinishWithRequirements(d, 0);
                Tell("Finished: " + d.label + ".");
            });
            Button(GAME, "finish_all_research", () =>
            {
                Find.ResearchManager.DebugSetAllProjectsFinished();
                Tell("Every research project is finished.");
            });
            Flag(GAME, "fast_research", null, on => DebugSettings.fastResearch = on);
            Button(GAME, "all_techprints", () =>
            {
                foreach (ResearchProjectDef d in DefDatabase<ResearchProjectDef>.AllDefsListForReading)
                    if (d.TechprintCount > 0 && !d.TechprintRequirementMet) Find.ResearchManager.AddTechprints(d, d.TechprintCount - d.TechprintsApplied);
                Tell("You have every techprint.");
            }, Royalty);
            Button(GAME, "anomaly_knowledge", () =>
            {
                Find.ResearchManager.ApplyKnowledge(KnowledgeCategoryDefOf.Basic, 10f);
                Find.ResearchManager.ApplyKnowledge(KnowledgeCategoryDefOf.Advanced, 10f);
                Tell("Your dark study projects moved ahead.");
            }, Anomaly);

            Flag(GAME, "fast_learning", null, on => DebugSettings.fastLearning = on);
            Button(GAME, "belief_points", () =>
            {
                Ideo ideo = Faction.OfPlayer.ideos.FluidIdeo;
                ideo.development.TryAddDevelopmentPoints(ideo.development.NextReformationDevelopmentPoints);
                Tell("Your fluid ideoligion can be reformed now.");
            }, () => Ideology() && Faction.OfPlayer.ideos?.FluidIdeo != null);
            Flag(GAME, "no_permit_cooldowns", () =>
            {
                if (!Host.Every(4)) return;
                foreach (Pawn p in People())
                    if (p.royalty != null)
                        foreach (FactionPermit f in p.royalty.AllFactionPermits)
                            if (f.OnCooldown) f.ResetCooldown();
            }).When = Royalty;
            Flag(GAME, "no_ritual_cooldowns", () =>
            {
                if (!Host.Every(4) || Faction.OfPlayer.ideos == null) return;
                foreach (Ideo i in Faction.OfPlayer.ideos.AllIdeos)
                    foreach (Precept p in i.PreceptsListForReading)
                    {
                        if (p is Precept_Ritual r && r.lastFinishedTick > 0) r.lastFinishedTick = -1;
                    }
            }).When = Ideology;

            bool devWas = false;
            Flag(GAME, "dev_mode", null, on =>
            {
                if (on) devWas = Prefs.DevMode;
                Prefs.DevMode = on || devWas;
            });
            Button(GAME, "leave_commitment", () =>
            {
                Current.Game.Info.permadeathMode = false;
                Current.Game.Info.permadeathModeUniqueName = null;
                Tell("You can save this game under any name now.");
            }, () => Current.Game.Info.permadeathMode);
        }

        // Extra game speed: more steps of the game's own clock per frame, for as long as the frame can
        // take them, so a high number slows the picture down a little instead of stopping it.
        private static void SpeedUp()
        {
            TickManager tm = Find.TickManager;
            double extra = Host.Connected ? extraSpeed.Value - 1 : 0;
            int now = tm.TicksGame;
            int went = lastTick < 0 || now < lastTick || now - lastTick > 600 ? 0 : now - lastTick;
            if (extra > 0 && !tm.Paused && went > 0)
            {
                owed = Math.Min(owed + went * extra, 600);
                long until = Stopwatch.GetTimestamp() + Stopwatch.Frequency / 40;
                while (owed >= 1 && !tm.Paused && Current.Game != null && Stopwatch.GetTimestamp() < until)
                {
                    tm.DoSingleTick();
                    owed--;
                }
            }
            else if (extra <= 0) owed = 0;
            lastTick = tm.TicksGame;
        }

        private static void FinishBuildings()
        {
            if (!OnMap()) return;
            Pawn worker = Worker;
            if (worker == null) return;
            foreach (Thing t in Here.listerThings.ThingsInGroup(ThingRequestGroup.Blueprint).ToList())
                if (t is Blueprint b && !b.Destroyed && b.Faction == Faction.OfPlayer && b is Blueprint_Build
                    && GenConstruct.FirstBlockingThing(b, worker) == null) b.TryReplaceWithSolidThing(worker, out Thing _, out bool _);
            foreach (Thing t in Here.listerThings.ThingsInGroup(ThingRequestGroup.BuildingFrame).ToList())
                if (t is Frame f && !f.Destroyed && f.Faction == Faction.OfPlayer) f.CompleteConstruction(worker);
        }

        private static void FinishWithRequirements(ResearchProjectDef d, int depth)
        {
            if (d.IsFinished || depth > 60) return;
            if (d.prerequisites != null) foreach (ResearchProjectDef p in d.prerequisites) FinishWithRequirements(p, depth + 1);
            if (d.hiddenPrerequisites != null) foreach (ResearchProjectDef p in d.hiddenPrerequisites) FinishWithRequirements(p, depth + 1);
            Find.ResearchManager.FinishProject(d, false, null, false);
        }
    }
}
