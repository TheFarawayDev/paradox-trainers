// Animals, mechanoids, prisoners, enemies, buildings that fight, and the gravship.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;
using Verse.AI;
using Verse.AI.Group;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static void RegisterUnits()
        {
            // Animals
            Fixed(Flag(UNITS, "animal_god_mode"), Who.Animals, 0f, "IncomingDamageFactor");
            Flag(UNITS, "animal_needs", () => { foreach (Pawn p in Animals()) FillNeeds(p); });
            Flag(UNITS, "animal_heal", () => { if (Host.Every(4)) foreach (Pawn p in Animals()) { HealInjuries(p, true); CureDiseases(p); } });
            Flag(UNITS, "animal_products", () =>
            {
                foreach (Pawn p in Animals())
                    foreach (ThingComp c in p.AllComps)
                    {
                        if (c is CompHasGatherableBodyResource r) Hidden.Fullness.SetValue(r, 1f);
                        else if (c is CompEggLayer e) Hidden.EggProgress.SetValue(e, 1f);
                    }
            });
            Times(UNITS, "animal_speed", Who.Animals, "MoveSpeed");
            Times(UNITS, "animal_damage", Who.Animals, "MeleeDamageFactor");
            Times(UNITS, "animal_carry", Who.Animals, "CarryingCapacity");
            Times(UNITS, "tame_chance", Who.People, "TameAnimalChance", "TrainAnimalChance");
            Button(UNITS, "train_all", () =>
            {
                foreach (Pawn p in Animals()) Train(p);
                Tell("Every animal of yours knows all it can learn.");
            });
            Button(UNITS, "sel_tame", () => InteractionWorker_RecruitAttempt.DoRecruit(Worker, Sel), () => HasPawn() && Sel.RaceProps.Animal && Sel.Faction != Faction.OfPlayer && Worker != null);
            Button(UNITS, "sel_train", () => Train(Sel), () => HasPawn() && Sel.RaceProps.Animal && Sel.Faction == Faction.OfPlayer);
            Button(UNITS, "tame_all", () =>
            {
                int n = 0;
                foreach (Pawn p in Here.mapPawns.AllPawnsSpawned.ToList())
                {
                    if (p.Faction != null || !p.RaceProps.Animal || p.Position.Fogged(Here)) continue;
                    p.SetFaction(Faction.OfPlayer);
                    n++;
                }
                Tell("Wild animals tamed: " + n + ".", n > 0);
            }, OnMap);

            // Mechanoids
            Entry mechGod = Flag(UNITS, "mech_god_mode");
            mechGod.When = Biotech;
            Fixed(mechGod, Who.Mechs, 0f, "IncomingDamageFactor");
            Flag(UNITS, "mech_energy", () => { foreach (Pawn p in Mechs()) FillNeeds(p, n => n is Need_MechEnergy); }).When = Biotech;
            Flag(UNITS, "mech_repair", () => { foreach (Pawn p in Mechs()) HealInjuries(p, true); }).When = Biotech;
            Times(UNITS, "mech_speed", Who.Mechs, "MoveSpeed");
            Times(UNITS, "mech_work_speed", Who.Mechs, "WorkSpeedGlobal");
            Plus(UNITS, "mech_bandwidth", Who.People, "MechBandwidth");
            Plus(UNITS, "mech_groups", Who.People, "MechControlGroups");
            Flag(UNITS, "instant_gestation", () =>
            {
                foreach (Building b in OurBuildings())
                    if (b is Building_MechGestator g && g.ActiveBill is Bill_Mech m && m.State == FormingState.Forming && m.formingTicks > 60f) m.formingTicks = 60f;
            }).When = Biotech;

            // New units
            Setting(UNITS, "spawn_amount", 1, Kind.Int);
            Choice(UNITS, "animal_choice");
            Button(UNITS, "spawn_animal", () => SpawnKind("animal_choice", "an animal"), OnMap);
            Choice(UNITS, "mech_choice", Biotech);
            Button(UNITS, "spawn_mech", () => SpawnKind("mech_choice", "a mechanoid"), () => Biotech() && OnMap());

            // Enemies
            Times(UNITS, "enemy_damage_taken", Who.Enemies, "IncomingDamageFactor");
            Times(UNITS, "enemy_speed", Who.Enemies, "MoveSpeed");
            Entry blind = Flag(UNITS, "enemies_miss");
            Fixed(blind, Who.Enemies, 0f, "ShootingAccuracyPawn", "MeleeHitChance");
            Flag(UNITS, "enemies_frozen", () => { if (OnMap()) foreach (Pawn p in Enemies()) p.stances?.stunner?.StunFor(300, null, false, false); });
            Button(UNITS, "down_enemies", () => ForEnemies("Enemies knocked down: ", p => { if (!p.Downed) HealthUtility.DamageUntilDowned(p, false); }), OnMap);
            Button(UNITS, "kill_enemies", () => ForEnemies("Enemies killed: ", p => p.Kill(null)), OnMap);
            Button(UNITS, "disarm_enemies", () => ForEnemies("Enemies disarmed: ", p => p.equipment?.DropAllEquipment(p.Position)), OnMap);
            Button(UNITS, "scare_enemies", () =>
            {
                ForEnemies("Enemies running away: ", p =>
                {
                    Lord old = p.GetLord();
                    old?.Notify_PawnLost(p, PawnLostCondition.ForcedToJoinOtherLord);
                    if (p.Faction == null || p.Downed) return;
                    LordMaker.MakeNewLord(p.Faction, new LordJob_ExitMapBest(LocomotionUrgency.Sprint, true, true), Here, new[] { p });
                });
            }, OnMap);

            // Prisoners and slaves
            Flag(UNITS, "easy_prisoners", () =>
            {
                if (!Host.Every(4)) return;
                foreach (Map m in Find.Maps)
                    foreach (Pawn p in m.mapPawns.PrisonersOfColonySpawned)
                    {
                        p.guest.resistance = 0f;
                        p.guest.will = 0f;
                        p.guest.Recruitable = true;
                    }
            });
            Flag(UNITS, "no_prison_breaks", () =>
            {
                foreach (Map m in Find.Maps)
                    foreach (Pawn p in m.mapPawns.PrisonersOfColonySpawned)
                        if (PrisonBreakUtility.IsPrisonBreaking(p)) p.GetLord()?.Notify_PawnLost(p, PawnLostCondition.ForcedByPlayerAction);
                foreach (Pawn p in People()) FillNeeds(p, n => n is Need_Suppression);
            });
            Button(UNITS, "recruit_prisoners", () =>
            {
                int n = 0;
                foreach (Pawn p in Here.mapPawns.PrisonersOfColonySpawned.ToList())
                {
                    InteractionWorker_RecruitAttempt.DoRecruit(Worker, p);
                    n++;
                }
                Tell(n == 0 ? "There are no prisoners on this map." : "Prisoners recruited: " + n + ".", n > 0);
            }, () => OnMap() && Worker != null);
            Flag(UNITS, "instant_recruit", null, on => DebugSettings.instantRecruit = on);
            Flag(UNITS, "entities_contained", () =>
            {
                foreach (Building b in OurBuildings())
                    if (b is Building_HoldingPlatform h && h.HeldPawn != null)
                    {
                        CompActivity c = h.HeldPawn.TryGetComp<CompActivity>();
                        if (c != null && c.ActivityLevel > 0.1f) c.SetActivity(0.1f);
                    }
            }).When = Anomaly;

            // Buildings that fight
            Flag(UNITS, "buildings_no_damage", () => { foreach (Building b in OurBuildings()) Mend(b); });
            Flag(UNITS, "turret_rapid_fire", () =>
            {
                foreach (Building b in OurBuildings())
                    if (b is Building_TurretGun t && (int)Hidden.TurretCooldown.GetValue(t) > 1) Hidden.TurretCooldown.SetValue(t, 1);
            });
            Flag(UNITS, "no_breakdowns", () => { if (Host.Every(4)) foreach (Building b in OurBuildings()) { CompBreakdownable c = b.TryGetComp<CompBreakdownable>(); if (c != null && c.BrokenDown) c.Notify_Repaired(); } });

            // Travel
            Flag(UNITS, "fast_caravans", null, on => DebugSettings.fastCaravans = on);
            Flag(UNITS, "gravship_range", null, on => DebugSettings.ignoreGravshipRange = on).When = Odyssey;
            Flag(UNITS, "gravship_no_cooldown", () =>
            {
                foreach (Building b in OurBuildings())
                    if (b is Building_GravEngine g && g.cooldownCompleteTick > Find.TickManager.TicksGame) g.cooldownCompleteTick = Find.TickManager.TicksGame;
            }).When = Odyssey;
        }

        private static void Train(Pawn p)
        {
            if (p.training == null) return;
            foreach (TrainableDef d in TrainableUtility.TrainableDefsInListOrder)
                if (p.training.CanAssignToTrain(d).Accepted) p.training.Train(d, null, true);
        }

        private static void ForEnemies(string what, Action<Pawn> act)
        {
            int n = 0;
            foreach (Pawn p in Enemies())
            {
                if (p.Position.Fogged(Here)) continue;
                act(p);
                n++;
            }
            Tell(n == 0 ? "There are no enemies in sight on this map." : what + n + ".", n > 0);
        }

        private static void SpawnKind(string choice, string what)
        {
            PawnKindDef d = Picked<PawnKindDef>(choice, what);
            if (d == null) return;
            int n = (int)Math.Max(1, Host.Find("spawn_amount").Value);
            Pawn boss = d.RaceProps.IsMechanoid ? Here.mapPawns.FreeColonistsSpawned.FirstOrDefault(MechanitorUtility.IsMechanitor) : null;
            for (int i = 0; i < n; i++)
            {
                Pawn p = PawnGenerator.GeneratePawn(d, Faction.OfPlayer);
                GenSpawn.Spawn(p, CellFinder.RandomClosewalkCellNear(DropSpot(), Here, 8), Here);
                if (boss != null && p.OverseerSubject != null) boss.relations.AddDirectRelation(PawnRelationDefOf.Overseer, p);
            }
            Tell("Arrived: " + d.label + " x" + n + ".");
        }
    }
}
