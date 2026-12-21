// The colony's people, and the person selected in the game.
using System;
using System.Collections.Generic;
using System.Linq;
using RimWorld;
using Verse;
using Verse.AI;

namespace ParadoxRimWorld
{
    internal static partial class Cheats
    {
        private static readonly Dictionary<Pawn, long> ages = new Dictionary<Pawn, long>();
        private static readonly Dictionary<SkillRecord, KeyValuePair<int, float>> skills = new Dictionary<SkillRecord, KeyValuePair<int, float>>();

        private static void RegisterPlayer()
        {
            Fixed(Flag(PLAYER, "god_mode"), Who.People, 0f, "IncomingDamageFactor");
            Flag(PLAYER, "auto_heal", () => { foreach (Pawn p in People()) HealInjuries(p, true); });
            Entry well = Flag(PLAYER, "no_disease", () =>
            {
                if (!Host.Every(4)) return;
                foreach (Pawn p in People())
                {
                    CureDiseases(p);
                    EndAddictions(p);
                }
            }, on => DebugSettings.enableRandomDiseases = !on);
            Fixed(well, Who.People, 0f, "FoodPoisonChance");

            Flag(PLAYER, "full_needs", () => { foreach (Pawn p in People()) FillNeeds(p); });
            Flag(PLAYER, "always_happy", () => FillNeed(People(), "Mood"));
            Entry calm = Flag(PLAYER, "no_mental_breaks", () =>
            {
                foreach (Pawn p in People())
                    if (p.InMentalState) p.mindState.mentalStateHandler.CurState.RecoverFromState();
            }, on => DebugSettings.enableRandomMentalStates = !on);
            Fixed(calm, Who.People, 0f, "MentalBreakThreshold");

            Entry proof = Flag(PLAYER, "environment_proof");
            Fixed(proof, Who.People, -1000f, "ComfyTemperatureMin");
            Fixed(proof, Who.People, 1000f, "ComfyTemperatureMax");
            Fixed(proof, Who.People, 1f, "ToxicResistance", "ToxicEnvironmentResistance", "VacuumResistance");
            Fixed(proof, Who.People, 0f, "Flammability");

            Entry aim = Flag(PLAYER, "perfect_aim");
            Fixed(aim, Who.People, 100f, "ShootingAccuracyPawn");
            Fixed(aim, Who.HeldWeapon, 1f, "AccuracyTouch", "AccuracyShort", "AccuracyMedium", "AccuracyLong");
            Fixed(aim, Who.People, 100f, "MeleeHitChance");
            Entry rapid = Flag(PLAYER, "rapid_fire");
            Fixed(rapid, Who.People, 0.01f, "AimingDelayFactor");
            Fixed(rapid, Who.People, 0.05f, "RangedCooldownFactor", "MeleeCooldownFactor");

            Flag(PLAYER, "no_aging", () =>
            {
                foreach (Pawn p in People())
                {
                    if (!p.ageTracker.Adult) continue;
                    long age = p.ageTracker.AgeBiologicalTicks;
                    if (!ages.TryGetValue(p, out long kept) || age < kept) ages[p] = age;
                    else if (age > kept) p.ageTracker.AgeBiologicalTicks = kept;
                }
            }, on => ages.Clear());
            Flag(PLAYER, "no_skill_loss", () =>
            {
                foreach (Pawn p in People())
                {
                    if (p.skills == null) continue;
                    foreach (SkillRecord s in p.skills.skills)
                    {
                        if (skills.TryGetValue(s, out var kept) && (s.levelInt < kept.Key || s.levelInt == kept.Key && s.xpSinceLastLevel < kept.Value))
                        {
                            s.levelInt = kept.Key;
                            s.xpSinceLastLevel = kept.Value;
                        }
                        else skills[s] = new KeyValuePair<int, float>(s.levelInt, s.xpSinceLastLevel);
                    }
                }
            }, on => skills.Clear());
            Flag(PLAYER, "unlimited_psyfocus", () =>
            {
                foreach (Pawn p in People())
                {
                    if (p.psychicEntropy == null) continue;
                    p.psychicEntropy.RemoveAllEntropy();
                    if (p.HasPsylink) p.psychicEntropy.RechargePsyfocus();
                }
            }).When = Royalty;
            Flag(PLAYER, "no_ability_cooldowns", () =>
            {
                foreach (Pawn p in Ours())
                {
                    if (p.abilities == null) continue;
                    foreach (Ability a in p.abilities.AllAbilitiesForReading)
                    {
                        if (a.OnCooldown) a.ResetCooldown();
                        if (a.UsesCharges && a.RemainingCharges < a.maxCharges) a.RemainingCharges = a.maxCharges;
                    }
                }
            });
            Flag(PLAYER, "full_gene_resources", () =>
            {
                foreach (Pawn p in People())
                    if (p.genes != null)
                        foreach (Gene g in p.genes.GenesListForReading)
                            if (g is Gene_Resource r) r.Value = r.Max;
            }).When = Biotech;
            Flag(PLAYER, "fast_childhood", () =>
            {
                foreach (Pawn p in People())
                {
                    if (p.ageTracker.Adult) continue;
                    if (p.needs?.learning != null) p.needs.learning.CurLevel = p.needs.learning.MaxLevel;
                    if (!p.ageTracker.AtMaxGrowthTier) p.ageTracker.growthPoints += 5f;
                }
            }).When = Biotech;

            Times(PLAYER, "move_speed", Who.People, "MoveSpeed");
            Times(PLAYER, "work_speed", Who.People, "WorkSpeedGlobal");
            Times(PLAYER, "learning_speed", Who.People, "GlobalLearningFactor");
            Times(PLAYER, "research_speed", Who.People, "ResearchSpeed");
            Times(PLAYER, "build_speed", Who.People, "ConstructionSpeed");
            Times(PLAYER, "mining_speed", Who.People, "MiningSpeed", "DeepDrillingSpeed");
            Times(PLAYER, "plant_speed", Who.People, "PlantWorkSpeed", "PruningSpeed");
            Times(PLAYER, "carry_amount", Who.People, "CarryingCapacity");
            Times(PLAYER, "doctor_skill", Who.People, "MedicalTendQuality", "MedicalTendSpeed", "MedicalSurgerySuccessChance");
            Times(PLAYER, "social_power", Who.People, "SocialImpact", "NegotiationAbility", "ArrestSuccessChance", "ConversionPower");
            Times(PLAYER, "melee_damage", Who.People, "MeleeDamageFactor");
            Times(PLAYER, "ranged_damage", Who.HeldWeapon, "RangedWeapon_DamageMultiplier");
            Times(PLAYER, "ranged_range", Who.HeldWeapon, "RangedWeapon_RangeMultiplier");
            Plus(PLAYER, "bonus_armor", Who.People, "ArmorRating_Sharp", "ArmorRating_Blunt", "ArmorRating_Heat");

            Button(PLAYER, "heal_everyone", () =>
            {
                foreach (Pawn p in People())
                {
                    HealInjuries(p, true);
                    CureDiseases(p);
                }
                Tell("Everyone in the colony is healthy again.");
            });
            Button(PLAYER, "max_skills_everyone", () =>
            {
                foreach (Pawn p in People()) MaxSkills(p);
                Tell("Every colonist has level 20 and a burning passion in every skill.");
            });
            Button(PLAYER, "add_colonist", () =>
            {
                Pawn p = PawnGenerator.GeneratePawn(PawnKindDefOf.Colonist, Faction.OfPlayer);
                GenSpawn.Spawn(p, CellFinder.RandomClosewalkCellNear(DropSpot(), Here, 6), Here);
                Tell(p.LabelShort + " joined the colony.");
            }, OnMap);
            Button(PLAYER, "resurrect_colonists", () =>
            {
                int n = 0;
                foreach (Thing t in Here.listerThings.ThingsInGroup(ThingRequestGroup.Corpse).ToList())
                    if (t is Corpse c && c.InnerPawn.Faction == Faction.OfPlayer && ResurrectionUtility.TryResurrect(c.InnerPawn)) n++;
                Tell(n == 0 ? "There is nobody of yours to bring back on this map." : "Back from the dead: " + n + ".", n > 0);
            }, OnMap);
        }

        private static void MaxSkills(Pawn p)
        {
            if (p.skills == null) return;
            foreach (SkillRecord s in p.skills.skills)
            {
                s.Level = SkillRecord.MaxLevel;
                s.xpSinceLastLevel = 0f;
                s.passion = Passion.Major;
            }
        }

        private static SkillRecord SelSkill()
        {
            uint h = Host.Find("skill_choice").Picked;
            return h == 0 ? null : Sel.skills.skills.FirstOrDefault(s => Host.Key32(s.def.defName) == h);
        }

        private static void RegisterSelected()
        {
            Choice(PLAYER, "skill_choice");
            Number(PLAYER, "sel_skill", Kind.Int, () => SelSkill().levelInt, v =>
            {
                SkillRecord r = SelSkill();
                skills.Remove(r);
                r.Level = (int)v;
                r.xpSinceLastLevel = 0f;
            }, () => HasPerson() && Sel.skills != null && SelSkill() != null);
            Number(PLAYER, "sel_age", Kind.Int, () => Sel.ageTracker.AgeBiologicalYears, v =>
            {
                ages.Remove(Sel);
                Sel.ageTracker.AgeBiologicalTicks = (long)v * 3600000L + 1;
            }, HasPawn);
            Number(PLAYER, "sel_psylink", Kind.Int, () => Sel.GetPsylinkLevel(), v => Sel.ChangePsylinkLevel((int)v - Sel.GetPsylinkLevel(), false),
                () => Royalty() && HasPerson());
            Number(PLAYER, "sel_honor", Kind.Int, () => Sel.royalty.GetFavor(Faction.OfEmpire), v =>
            {
                int more = (int)v - Sel.royalty.GetFavor(Faction.OfEmpire);
                if (more > 0) Sel.royalty.GainFavor(Faction.OfEmpire, more);
                else Sel.royalty.SetFavor(Faction.OfEmpire, (int)v);
            }, () => Royalty() && HasPerson() && Sel.royalty != null && Faction.OfEmpire != null);

            Button(PLAYER, "sel_max_skills", () =>
            {
                MaxSkills(Sel);
                Tell(Sel.LabelShort + " has level 20 and a burning passion in every skill.");
            }, () => HasPerson() && Sel.skills != null);
            Button(PLAYER, "sel_heal", () =>
            {
                HealInjuries(Sel, true);
                CureDiseases(Sel);
                EndAddictions(Sel);
                if (Sel.InMentalState) Sel.mindState.mentalStateHandler.CurState.RecoverFromState();
                Tell(Sel.LabelShort + " is healthy again.");
            }, HasPawn);
            Button(PLAYER, "sel_fill_needs", () => FillNeeds(Sel), HasPawn);
            Button(PLAYER, "sel_inspire", () =>
            {
                InspirationDef d = Sel.mindState.inspirationHandler.GetRandomAvailableInspirationDef();
                if (d == null || !Sel.mindState.inspirationHandler.TryStartInspiration(d)) Tell(Sel.LabelShort + " cannot be inspired right now.", false);
            }, HasPerson);
            Button(PLAYER, "sel_recruit", () =>
            {
                Pawn p = Sel;
                if (p.RaceProps.IsMechanoid || Worker == null) p.SetFaction(Faction.OfPlayer);
                else InteractionWorker_RecruitAttempt.DoRecruit(Worker, p);
            }, () => HasPawn() && Sel.Faction != Faction.OfPlayer);
            Button(PLAYER, "sel_convert", () =>
            {
                Sel.ideo.SetIdeo(Faction.OfPlayer.ideos.PrimaryIdeo);
                Tell(Sel.LabelShort + " now shares your beliefs.");
            }, () => Ideology() && HasPerson() && Sel.ideo != null);
            Button(PLAYER, "sel_remove_traits", () =>
            {
                TraitSet t = Sel.story.traits;
                for (int i = t.allTraits.Count - 1; i >= 0; i--) t.RemoveTrait(t.allTraits[i]);
                Tell(Sel.LabelShort + " has no traits now.");
            }, () => HasPerson() && Sel.story?.traits != null);
            Choice(PLAYER, "trait_choice");
            Button(PLAYER, "sel_add_trait", AddTrait, () => HasPerson() && Sel.story?.traits != null);
            Choice(PLAYER, "part_choice");
            Button(PLAYER, "sel_add_part", () => AddPart(Sel), HasPawn);
            Choice(PLAYER, "ability_choice");
            Button(PLAYER, "sel_add_ability", () =>
            {
                AbilityDef d = Picked<AbilityDef>("ability_choice", "an ability");
                if (d == null) return;
                if (d.IsPsycast && Sel.GetPsylinkLevel() < d.level) Sel.ChangePsylinkLevel(d.level - Sel.GetPsylinkLevel(), false);
                Sel.abilities.GainAbility(d);
                Tell(Sel.LabelShort + " learned " + d.label + ".");
            }, () => HasPerson() && Sel.abilities != null);
            Choice(PLAYER, "xenotype_choice", Biotech);
            Button(PLAYER, "sel_set_xenotype", () =>
            {
                XenotypeDef d = Picked<XenotypeDef>("xenotype_choice", "a xenotype");
                if (d == null) return;
                Sel.genes.SetXenotype(d);
                Tell(Sel.LabelShort + " changed into: " + d.label + ".");
            }, () => Biotech() && HasPerson() && Sel.genes != null);
            Choice(PLAYER, "gene_choice", Biotech);
            Button(PLAYER, "sel_add_gene", () =>
            {
                GeneDef d = Picked<GeneDef>("gene_choice", "a gene");
                if (d == null) return;
                Sel.genes.AddGene(d, true);
                Tell(Sel.LabelShort + " has a new gene: " + d.label + ".");
            }, () => Biotech() && HasPerson() && Sel.genes != null);
            Button(PLAYER, "sel_give_birth", () => { foreach (Hediff h in Sel.health.hediffSet.hediffs.ToList()) if (h is Hediff_Pregnant) h.Severity = 0.9999f; },
                () => HasPawn() && Sel.health.hediffSet.hediffs.Any(h => h is Hediff_Pregnant));
            Button(PLAYER, "sel_resurrect", () =>
            {
                Pawn p = Sel;
                bool ok = ResurrectionUtility.TryResurrect(p);
                Tell(ok ? p.LabelShort + " is back from the dead." : "That body is too far gone.", ok);
            }, HasCorpse);
            Button(PLAYER, "sel_kill", () => Sel.Kill(null), HasPawn);
        }

        private static void AddTrait()
        {
            uint h = Host.Find("trait_choice").Picked;
            foreach (TraitDef d in DefDatabase<TraitDef>.AllDefsListForReading)
                foreach (TraitDegreeData g in d.degreeDatas)
                {
                    if (Host.Key32(d.defName + ":" + g.degree) != h) continue;
                    TraitSet traits = Sel.story.traits;
                    Trait old = traits.allTraits.FirstOrDefault(t => t.def == d);
                    if (old != null) traits.RemoveTrait(old);
                    traits.GainTrait(new Trait(d, g.degree, true), true);
                    Tell(Sel.LabelShort + " has a new trait: " + g.label + ".");
                    return;
                }
            Tell(h == 0 ? "Choose a trait first." : "That needs an expansion you are not playing with.", false);
        }

        // Adds an implant or an artificial part the way its operation would, on every body part it fits.
        private static void AddPart(Pawn p)
        {
            HediffDef d = Picked<HediffDef>("part_choice", "a body part");
            if (d == null) return;
            RecipeDef recipe = DefDatabase<RecipeDef>.AllDefsListForReading.FirstOrDefault(r => r.addsHediff == d && r.appliedOnFixedBodyParts != null && r.appliedOnFixedBodyParts.Count > 0);
            int n = 0;
            if (recipe != null)
            {
                foreach (BodyPartRecord part in p.RaceProps.body.AllParts.Where(b => recipe.appliedOnFixedBodyParts.Contains(b.def)).ToList())
                {
                    if (p.health.hediffSet.hediffs.Any(h => h.def == d && h.Part == part)) continue;
                    if (typeof(Hediff_AddedPart).IsAssignableFrom(d.hediffClass)) p.health.RestorePart(part);
                    p.health.AddHediff(d, part);
                    n++;
                }
            }
            Tell(n > 0 ? p.LabelShort + " received: " + d.label + " x" + n + "." : "That does not fit " + p.LabelShort + ".", n > 0);
        }
    }
}
