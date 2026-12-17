// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public static class MechanitorUtility
{
    public static global::System.Boolean @IsMechanitor(global::Verse.Pawn @pawn) => throw null;
}
namespace RimWorld
{
    public class Ability
    {
        public global::System.Int32 @maxCharges;
        public Ability() { }
        public global::System.Boolean @UsesCharges { get => throw null; }
        public global::System.Int32 @RemainingCharges { get => throw null; set { } }
        public global::System.Boolean @OnCooldown { get => throw null; }
        public void @ResetCooldown() => throw null;
    }
    public class AbilityDef : global::Verse.Def
    {
        public global::System.Int32 @level;
        public AbilityDef() { }
        public global::System.Boolean @IsPsycast { get => throw null; }
    }
    public class Apparel : global::Verse.ThingWithComps
    {
        public Apparel() { }
        public global::System.Boolean @WornByCorpse { get => throw null; set { } }
    }
    public enum ArtGenerationContext : byte { @Outsider = 0, @Colony = 1 }
    public abstract class Bill
    {
        public Bill() { }
    }
    public class Bill_Autonomous : global::RimWorld.Bill_Production
    {
        public global::System.Single @formingTicks;
        public Bill_Autonomous() { }
        public global::RimWorld.FormingState @State { get => throw null; }
    }
    public abstract class Bill_Mech : global::RimWorld.Bill_Autonomous
    {
        public Bill_Mech() { }
    }
    public class Bill_Production : global::RimWorld.Bill
    {
        public Bill_Production() { }
    }
    public class Blight : global::Verse.Thing
    {
        public Blight() { }
    }
    public abstract class Blueprint : global::Verse.ThingWithComps
    {
        public Blueprint() { }
        public virtual global::System.Boolean @TryReplaceWithSolidThing(global::Verse.Pawn @workerPawn, out global::Verse.Thing @createdThing, out global::System.Boolean @jobEnded) => throw null;
    }
    public class Blueprint_Build : global::RimWorld.Blueprint
    {
        public Blueprint_Build() { }
    }
    public class Building_GravEngine : global::Verse.Building
    {
        public global::System.Int32 @cooldownCompleteTick;
        public Building_GravEngine() { }
    }
    public class Building_HoldingPlatform : global::Verse.Building, global::Verse.IThingHolder
    {
        public Building_HoldingPlatform() { }
        public global::Verse.Pawn @HeldPawn { get => throw null; }
    }
    public class Building_MechGestator : global::RimWorld.Building_WorkTableAutonomous, global::Verse.IThingHolder
    {
        public Building_MechGestator() { }
    }
    public abstract class Building_Turret : global::Verse.Building
    {
        public Building_Turret() { }
    }
    public class Building_TurretGun : global::RimWorld.Building_Turret
    {
        public Building_TurretGun() { }
    }
    public class Building_WorkTable : global::Verse.Building
    {
        public Building_WorkTable() { }
    }
    public class Building_WorkTableAutonomous : global::RimWorld.Building_WorkTable, global::Verse.IThingHolder
    {
        public Building_WorkTableAutonomous() { }
        public global::RimWorld.Bill_Autonomous @ActiveBill { get => throw null; }
    }
    public class CompActivity : global::Verse.ThingComp
    {
        public CompActivity() { }
        public global::System.Single @ActivityLevel { get => throw null; }
        public void @SetActivity(global::System.Single @activity, global::System.Boolean @dontDirtyGraphic = false) => throw null;
    }
    public class CompApparelVerbOwner : global::Verse.ThingComp
    {
        public CompApparelVerbOwner() { }
    }
    public class CompApparelVerbOwner_Charged : global::RimWorld.CompApparelVerbOwner
    {
        public CompApparelVerbOwner_Charged() { }
        public global::System.Int32 @MaxCharges { get => throw null; }
    }
    public class CompBiocodable : global::Verse.ThingComp
    {
        public CompBiocodable() { }
        public global::System.Boolean @Biocoded { get => throw null; }
        public virtual void @UnCode() => throw null;
    }
    public class CompBreakdownable : global::Verse.ThingComp
    {
        public CompBreakdownable() { }
        public global::System.Boolean @BrokenDown { get => throw null; }
        public void @Notify_Repaired() => throw null;
    }
    public class CompEggLayer : global::Verse.ThingComp
    {
        public CompEggLayer() { }
    }
    public abstract class CompHasGatherableBodyResource : global::Verse.ThingComp
    {
        public CompHasGatherableBodyResource() { }
    }
    public class CompOverseerSubject : global::Verse.ThingComp
    {
        public CompOverseerSubject() { }
    }
    public abstract class CompPower : global::Verse.ThingComp
    {
        public CompPower() { }
    }
    public class CompPowerBattery : global::RimWorld.CompPower
    {
        public CompPowerBattery() { }
        public void @SetStoredEnergyPct(global::System.Single @pct) => throw null;
    }
    public class CompProperties_Refuelable : global::Verse.CompProperties
    {
        public global::System.Single @fuelCapacity;
        public CompProperties_Refuelable() { }
    }
    public class CompQuality : global::Verse.ThingComp
    {
        public CompQuality() { }
        public global::RimWorld.QualityCategory @Quality { get => throw null; }
        public void @SetQuality(global::RimWorld.QualityCategory @q, global::RimWorld.ArtGenerationContext? @source) => throw null;
    }
    public class CompRefuelable : global::Verse.ThingComp_VacuumAware
    {
        public CompRefuelable() { }
        public global::RimWorld.CompProperties_Refuelable @Props { get => throw null; }
        public global::System.Single @Fuel { get => throw null; }
        public void @Refuel(global::System.Single @amount) => throw null;
    }
    public class CompRottable : global::Verse.ThingComp
    {
        public CompRottable() { }
        public global::System.Single @RotProgress { set { } }
        public global::RimWorld.RotStage @Stage { get => throw null; }
    }
    public class CompShield : global::Verse.ThingComp
    {
        public CompShield() { }
        public global::RimWorld.ShieldState @ShieldState { get => throw null; }
    }
    public static class DesignationDefOf
    {
        public static global::Verse.DesignationDef @CutPlant;
        public static global::Verse.DesignationDef @Deconstruct;
        public static global::Verse.DesignationDef @HarvestPlant;
        public static global::Verse.DesignationDef @Mine;
        public static global::Verse.DesignationDef @MineVein;
    }
    public class Difficulty
    {
        public global::System.Boolean @allowBigThreats;
        public global::System.Boolean @allowIntroThreats;
        public global::System.Single @butcherYieldFactor;
        public global::System.Single @colonistMoodOffset;
        public global::System.Single @cropYieldFactor;
        public global::System.Single @deepDrillInfestationChanceFactor;
        public global::System.Single @diseaseIntervalFactor;
        public global::System.Single @enemyDeathOnDownedChanceFactor;
        public global::System.Single @foodPoisonChanceFactor;
        public global::System.Single @friendlyFireChanceFactor;
        public global::System.Single @maintenanceCostFactor;
        public global::System.Single @manhunterChanceOnDamageFactor;
        public global::System.Single @mineYieldFactor;
        public global::System.Single @playerPawnInfectionChanceFactor;
        public global::System.Single @questRewardValueFactor;
        public global::System.Single @raidLootPointsFactor;
        public global::System.Single @researchSpeedFactor;
        public global::System.Single @threatScale;
        public global::System.Single @tradePriceFactorLoss;
        public Difficulty() { }
    }
    public class DifficultyDef : global::Verse.Def
    {
        public global::System.Boolean @allowBigThreats;
        public global::System.Boolean @allowIntroThreats;
        public global::System.Boolean @isCustom;
        public DifficultyDef() { }
    }
    public static class DropCellFinder
    {
        public static global::Verse.IntVec3 @TradeDropSpot(global::Verse.Map @map) => throw null;
    }
    public class Faction
    {
        public global::RimWorld.FactionDef @def;
        public global::System.Boolean @defeated;
        public global::RimWorld.FactionIdeosTracker @ideos;
        public Faction() { }
        public global::System.Boolean @IsPlayer { get => throw null; }
        public global::System.Int32 @PlayerGoodwill { get => throw null; }
        public global::System.Boolean @HasGoodwill { get => throw null; }
        public static global::RimWorld.Faction @OfPlayer { get => throw null; }
        public static global::RimWorld.Faction @OfEmpire { get => throw null; }
        public static global::RimWorld.Faction @OfPlayerSilentFail { get => throw null; }
        public global::System.Boolean @TryAffectGoodwillWith(global::RimWorld.Faction @other, global::System.Int32 @goodwillChange, global::System.Boolean @canSendMessage = true, global::System.Boolean @canSendHostilityLetter = true, global::RimWorld.HistoryEventDef @reason = default, global::RimWorld.Planet.GlobalTargetInfo? @lookTarget = default) => throw null;
    }
    public class FactionDef : global::Verse.Def
    {
        public global::System.Boolean @permanentEnemy;
        public FactionDef() { }
    }
    public class FactionIdeosTracker
    {
        public FactionIdeosTracker() { }
        public global::RimWorld.Ideo @PrimaryIdeo { get => throw null; }
        public global::System.Collections.Generic.IEnumerable<global::RimWorld.Ideo> @AllIdeos { get => throw null; }
        public global::RimWorld.Ideo @FluidIdeo { get => throw null; }
    }
    public class FactionManager
    {
        public FactionManager() { }
        public global::System.Collections.Generic.IEnumerable<global::RimWorld.Faction> @AllFactionsVisible { get => throw null; }
    }
    public class FactionPermit
    {
        public FactionPermit() { }
        public global::System.Boolean @OnCooldown { get => throw null; }
        public void @ResetCooldown() => throw null;
    }
    public static class FactionUtility
    {
        public static global::System.Boolean @HostileTo(this global::RimWorld.Faction @fac, global::RimWorld.Faction @other) => throw null;
    }
    public static class ForbidUtility
    {
        public static void @SetForbidden(this global::Verse.Thing @t, global::System.Boolean @value, global::System.Boolean @warnOnFail = true) => throw null;
    }
    public enum FormingState : int { @Gathering = 0, @Preparing = 1, @Forming = 2, @Formed = 3 }
    public class Frame : global::Verse.Building, global::Verse.IThingHolder
    {
        public Frame() { }
        public void @CompleteConstruction(global::Verse.Pawn @worker) => throw null;
    }
    public class GameCondition
    {
        public GameCondition() { }
        public virtual void @End() => throw null;
    }
    public static class GameConditionMaker
    {
        public static global::RimWorld.GameCondition @MakeCondition(global::Verse.GameConditionDef @def, global::System.Int32 @duration = -1) => throw null;
    }
    public class GameConditionManager
    {
        public GameConditionManager() { }
        public global::System.Collections.Generic.List<global::RimWorld.GameCondition> @ActiveConditions { get => throw null; }
        public void @RegisterCondition(global::RimWorld.GameCondition @cond) => throw null;
    }
    public static class GenConstruct
    {
        public static global::Verse.Thing @FirstBlockingThing(global::Verse.Thing @constructible, global::Verse.Pawn @pawnToIgnore) => throw null;
    }
    public static class GenDate
    {
        public const global::System.Int32 @TicksPerDay = 60000;
        public const global::System.Int32 @TicksPerHour = 2500;
        public const global::System.Int32 @TicksPerQuadrum = 900000;
    }
    public static class GenGuest
    {
        public static void @EnslavePrisoner(global::Verse.Pawn @warden, global::Verse.Pawn @prisoner) => throw null;
    }
    public static class GenHostility
    {
        public static global::System.Boolean @HostileTo(this global::Verse.Thing @t, global::RimWorld.Faction @fac) => throw null;
    }
    public static class GenLocalDate
    {
        public static global::System.Int32 @HourOfDay(global::Verse.Map @map) => throw null;
    }
    public static class GenStuff
    {
        public static global::Verse.ThingDef @DefaultStuffFor(global::Verse.BuildableDef @bd) => throw null;
    }
    public abstract class Gene_Resource : global::Verse.Gene
    {
        public Gene_Resource() { }
        public virtual global::System.Single @Max { get => throw null; }
        public virtual global::System.Single @Value { set { } }
    }
    public static class HediffDefOf
    {
        public static global::Verse.HediffDef @BloodLoss;
    }
    public class Hediff_Addiction : global::Verse.HediffWithComps
    {
        public Hediff_Addiction() { }
    }
    public class HistoryEventDef : global::Verse.Def
    {
        public HistoryEventDef() { }
    }
    public static class HistoryEventDefOf
    {
        public static global::RimWorld.HistoryEventDef @DebugGoodwill;
    }
    public interface IIncidentTarget
    {
    }
    public class Ideo
    {
        public global::RimWorld.IdeoDevelopmentTracker @development;
        public Ideo() { }
        public global::System.Collections.Generic.List<global::RimWorld.Precept> @PreceptsListForReading { get => throw null; }
    }
    public class IdeoDevelopmentTracker
    {
        public IdeoDevelopmentTracker() { }
        public global::System.Int32 @NextReformationDevelopmentPoints { get => throw null; }
        public global::System.Boolean @TryAddDevelopmentPoints(global::System.Int32 @pointsToAdd) => throw null;
    }
    public class IncidentCategoryDef : global::Verse.Def
    {
        public IncidentCategoryDef() { }
    }
    public class IncidentDef : global::Verse.Def
    {
        public global::RimWorld.IncidentCategoryDef @category;
        public IncidentDef() { }
        public global::RimWorld.IncidentWorker @Worker { get => throw null; }
        public global::System.Boolean @TargetAllowed(global::RimWorld.IIncidentTarget @target) => throw null;
    }
    public class IncidentParms
    {
        public global::System.Boolean @forced;
        public IncidentParms() { }
    }
    public class IncidentWorker
    {
        public IncidentWorker() { }
        public global::System.Boolean @TryExecute(global::RimWorld.IncidentParms @parms) => throw null;
    }
    public class InspirationDef : global::Verse.Def
    {
        public InspirationDef() { }
    }
    public class InspirationHandler
    {
        public InspirationHandler() { }
        public global::RimWorld.InspirationDef @GetRandomAvailableInspirationDef() => throw null;
        public global::System.Boolean @TryStartInspiration(global::RimWorld.InspirationDef @def, global::System.String @reason = default, global::System.Boolean @sendLetter = true) => throw null;
    }
    public class InteractionWorker
    {
        public InteractionWorker() { }
    }
    public class InteractionWorker_RecruitAttempt : global::RimWorld.InteractionWorker
    {
        public InteractionWorker_RecruitAttempt() { }
        public static void @DoRecruit(global::Verse.Pawn @recruiter, global::Verse.Pawn @recruitee, global::System.Boolean @useAudiovisualEffects = true) => throw null;
    }
    public class KnowledgeCategoryDef : global::Verse.Def
    {
        public KnowledgeCategoryDef() { }
    }
    public static class KnowledgeCategoryDefOf
    {
        public static global::RimWorld.KnowledgeCategoryDef @Advanced;
        public static global::RimWorld.KnowledgeCategoryDef @Basic;
    }
    public class ListerBuildingsRepairable
    {
        public ListerBuildingsRepairable() { }
        public void @Notify_BuildingRepaired(global::Verse.Building @b) => throw null;
    }
    public class ListerFilthInHomeArea
    {
        public ListerFilthInHomeArea() { }
        public global::System.Collections.Generic.List<global::Verse.Thing> @FilthInHomeArea { get => throw null; }
    }
    public static class MessageTypeDefOf
    {
        public static global::Verse.MessageTypeDef @RejectInput;
        public static global::Verse.MessageTypeDef @TaskCompletion;
    }
    public class Mineable : global::Verse.Building
    {
        public Mineable() { }
        public void @DestroyMined(global::Verse.Pawn @pawn) => throw null;
    }
    public class MinifiedThing : global::Verse.ThingWithComps, global::Verse.IThingHolder
    {
        public MinifiedThing() { }
        public global::Verse.Thing @InnerThing { get => throw null; }
    }
    public static class MinifyUtility
    {
        public static global::RimWorld.MinifiedThing @MakeMinified(this global::Verse.Thing @thing, global::Verse.DestroyMode @destroyMode = (global::Verse.DestroyMode)(0)) => throw null;
    }
    public abstract class Need
    {
        public global::RimWorld.NeedDef @def;
        public Need() { }
        public virtual global::System.Single @MaxLevel { get => throw null; }
        public virtual global::System.Single @CurLevel { set { } }
        public global::System.Single @CurLevelPercentage { get => throw null; set { } }
    }
    public class NeedDef : global::Verse.Def
    {
        public NeedDef() { }
    }
    public class Need_Learning : global::RimWorld.Need
    {
        public Need_Learning() { }
    }
    public class Need_MechEnergy : global::RimWorld.Need
    {
        public Need_MechEnergy() { }
    }
    public class Need_Suppression : global::RimWorld.Need
    {
        public Need_Suppression() { }
    }
    public class PassingShip
    {
        public PassingShip() { }
        public virtual global::System.String @FullTitle { get => throw null; }
    }
    public class PassingShipManager
    {
        public global::System.Collections.Generic.List<global::RimWorld.PassingShip> @passingShips;
        public PassingShipManager() { }
        public void @AddShip(global::RimWorld.PassingShip @vis) => throw null;
    }
    public enum Passion : byte { @None = 0, @Minor = 1, @Major = 2 }
    public static class PawnKindDefOf
    {
        public static global::Verse.PawnKindDef @Colonist;
    }
    public class PawnRelationDef : global::Verse.Def
    {
        public PawnRelationDef() { }
    }
    public static class PawnRelationDefOf
    {
        public static global::RimWorld.PawnRelationDef @Overseer;
    }
    public static class PawnUtility
    {
        public static void @ChangePsylinkLevel(this global::Verse.Pawn @pawn, global::System.Int32 @levelOffset, global::System.Boolean @sendLetter = true) => throw null;
        public static global::System.Int32 @GetPsylinkLevel(this global::Verse.Pawn @pawn) => throw null;
    }
    public class Pawn_AbilityTracker
    {
        public Pawn_AbilityTracker() { }
        public global::System.Collections.Generic.List<global::RimWorld.Ability> @AllAbilitiesForReading { get => throw null; }
        public void @GainAbility(global::RimWorld.AbilityDef @def) => throw null;
    }
    public class Pawn_ApparelTracker : global::Verse.IThingHolder
    {
        public global::Verse.Pawn @pawn;
        public Pawn_ApparelTracker() { }
        public global::System.Collections.Generic.List<global::RimWorld.Apparel> @WornApparel { get => throw null; }
    }
    public class Pawn_GeneTracker
    {
        public Pawn_GeneTracker() { }
        public global::System.Collections.Generic.List<global::Verse.Gene> @GenesListForReading { get => throw null; }
        public global::Verse.Gene @AddGene(global::Verse.GeneDef @geneDef, global::System.Boolean @xenogene) => throw null;
        public void @SetXenotype(global::RimWorld.XenotypeDef @xenotype) => throw null;
    }
    public class Pawn_GuestTracker
    {
        public global::System.Single @resistance;
        public global::System.Single @will;
        public Pawn_GuestTracker() { }
        public global::System.Boolean @Recruitable { set { } }
    }
    public class Pawn_IdeoTracker
    {
        public Pawn_IdeoTracker() { }
        public global::RimWorld.Ideo @Ideo { get => throw null; }
        public global::System.Single @Certainty { get => throw null; }
        public void @OffsetCertainty(global::System.Single @offset) => throw null;
        public void @SetIdeo(global::RimWorld.Ideo @ideo) => throw null;
    }
    public class Pawn_NeedsTracker
    {
        public global::RimWorld.Need_Learning @learning;
        public Pawn_NeedsTracker() { }
        public global::System.Collections.Generic.List<global::RimWorld.Need> @AllNeeds { get => throw null; }
    }
    public class Pawn_PsychicEntropyTracker
    {
        public Pawn_PsychicEntropyTracker() { }
        public void @RechargePsyfocus() => throw null;
        public void @RemoveAllEntropy() => throw null;
    }
    public class Pawn_RelationsTracker
    {
        public Pawn_RelationsTracker() { }
        public void @AddDirectRelation(global::RimWorld.PawnRelationDef @def, global::Verse.Pawn @otherPawn) => throw null;
    }
    public class Pawn_RoyaltyTracker
    {
        public Pawn_RoyaltyTracker() { }
        public global::System.Collections.Generic.List<global::RimWorld.FactionPermit> @AllFactionPermits { get => throw null; }
        public void @GainFavor(global::RimWorld.Faction @faction, global::System.Int32 @amount) => throw null;
        public global::System.Int32 @GetFavor(global::RimWorld.Faction @faction) => throw null;
        public void @SetFavor(global::RimWorld.Faction @faction, global::System.Int32 @amount, global::System.Boolean @notifyOnFavorChanged = true) => throw null;
    }
    public class Pawn_SkillTracker
    {
        public global::System.Collections.Generic.List<global::RimWorld.SkillRecord> @skills;
        public Pawn_SkillTracker() { }
        public global::RimWorld.SkillRecord @GetSkill(global::RimWorld.SkillDef @skillDef) => throw null;
    }
    public class Pawn_StoryTracker
    {
        public global::RimWorld.TraitSet @traits;
        public Pawn_StoryTracker() { }
    }
    public class Pawn_TrainingTracker
    {
        public Pawn_TrainingTracker() { }
        public global::Verse.AcceptanceReport @CanAssignToTrain(global::RimWorld.TrainableDef @td) => throw null;
        public void @Train(global::RimWorld.TrainableDef @td, global::Verse.Pawn @trainer, global::System.Boolean @complete = false) => throw null;
    }
    public static class PawnsFinder
    {
        public static global::System.Collections.Generic.List<global::Verse.Pawn> @AllMapsCaravansAndTravellingTransporters_Alive_OfPlayerFaction { get => throw null; }
    }
    public class Plant : global::Verse.ThingWithComps
    {
        public global::System.Boolean @sown;
        public Plant() { }
        public virtual global::System.Single @Growth { get => throw null; set { } }
        public global::RimWorld.Blight @Blight { get => throw null; }
        public virtual void @PlantCollected(global::Verse.Pawn @by, global::RimWorld.PlantDestructionMode @plantDestructionMode) => throw null;
        public virtual global::System.Int32 @YieldNow() => throw null;
    }
    public enum PlantDestructionMode : int { @Smash = 0, @Flame = 1, @Chop = 2, @Cut = 3 }
    public class PlantProperties
    {
        public global::Verse.ThingDef @harvestedThingDef;
        public PlantProperties() { }
    }
    public class Precept
    {
        public Precept() { }
    }
    public class Precept_Ritual : global::RimWorld.Precept
    {
        public global::System.Int32 @lastFinishedTick;
        public Precept_Ritual() { }
    }
    public static class PrisonBreakUtility
    {
        public static global::System.Boolean @IsPrisonBreaking(global::Verse.Pawn @pawn) => throw null;
    }
    public enum QualityCategory : byte { @Awful = 0, @Poor = 1, @Normal = 2, @Good = 3, @Excellent = 4, @Masterwork = 5, @Legendary = 6 }
    public static class QualityUtility
    {
        public static global::System.Boolean @TryGetQuality(this global::Verse.Thing @t, out global::RimWorld.QualityCategory @qc) => throw null;
    }
    public class ResearchManager
    {
        public ResearchManager() { }
        public void @AddTechprints(global::Verse.ResearchProjectDef @proj, global::System.Int32 @amount) => throw null;
        public void @ApplyKnowledge(global::RimWorld.KnowledgeCategoryDef @category, global::System.Single @amount) => throw null;
        public void @DebugSetAllProjectsFinished() => throw null;
        public void @FinishProject(global::Verse.ResearchProjectDef @proj, global::System.Boolean @doCompletionDialog = false, global::Verse.Pawn @researcher = default, global::System.Boolean @doCompletionLetter = true) => throw null;
        public global::Verse.ResearchProjectDef @GetProject(global::RimWorld.KnowledgeCategoryDef @category = default) => throw null;
    }
    public class ResurrectionParams
    {
        public ResurrectionParams() { }
    }
    public static class ResurrectionUtility
    {
        public static global::System.Boolean @TryResurrect(global::Verse.Pawn @pawn, global::RimWorld.ResurrectionParams @parms = default) => throw null;
    }
    public enum RotStage : byte { @Fresh = 0, @Rotting = 1, @Dessicated = 2 }
    public class Selector
    {
        public Selector() { }
        public global::System.Collections.Generic.List<global::System.Object> @SelectedObjects { get => throw null; }
        public global::Verse.Thing @SingleSelectedThing { get => throw null; }
    }
    public enum ShieldState : byte { @Active = 0, @Resetting = 1, @Disabled = 2 }
    public class SkillDef : global::Verse.Def
    {
        public SkillDef() { }
    }
    public class SkillRecord
    {
        public const global::System.Int32 @MaxLevel = 20;
        public global::System.Int32 @levelInt;
        public global::RimWorld.Passion @passion;
        public global::System.Single @xpSinceLastLevel;
        public SkillRecord() { }
        public global::System.Int32 @Level { set { } }
    }
    public class StatDef : global::Verse.Def
    {
        public global::System.Boolean @immutable;
        public global::System.Single @maxValue;
        public global::System.Single @minValue;
        public global::System.Collections.Generic.List<global::RimWorld.StatPart> @parts;
        public global::Verse.SimpleCurve @postProcessCurve;
        public StatDef() { }
        public global::RimWorld.StatWorker @Worker { get => throw null; }
    }
    public static class StatDefOf
    {
        public static global::RimWorld.StatDef @EnergyShieldEnergyMax;
    }
    public static class StatExtension
    {
        public static global::System.Single @GetStatValue(this global::Verse.Thing @thing, global::RimWorld.StatDef @stat, global::System.Boolean @applyPostProcess = true, global::System.Int32 @cacheStaleAfterTicks = -1) => throw null;
    }
    public abstract class StatPart
    {
        public global::RimWorld.StatDef @parentStat;
        public StatPart() => throw null;
        public virtual global::System.String @ExplanationPart(global::RimWorld.StatRequest @req) => throw null;
        public virtual void @TransformValue(global::RimWorld.StatRequest @req, ref global::System.Single @val) => throw null;
    }
    public struct StatRequest
    {
        public global::Verse.Thing @Thing { get => throw null; }
    }
    public class StatWorker
    {
        public StatWorker() { }
        public void @SetCacheability(global::System.Boolean @immutable) => throw null;
    }
    public class Storyteller
    {
        public global::RimWorld.Difficulty @difficulty;
        public global::RimWorld.DifficultyDef @difficultyDef;
        public Storyteller() { }
    }
    public static class StorytellerUtility
    {
        public static global::RimWorld.IncidentParms @DefaultParmsNow(global::RimWorld.IncidentCategoryDef @incCat, global::RimWorld.IIncidentTarget @target) => throw null;
    }
    public class StunHandler
    {
        public StunHandler() { }
        public void @StunFor(global::System.Int32 @ticks, global::Verse.Thing @instigator, global::System.Boolean @addBattleLog = true, global::System.Boolean @showMote = true, global::System.Boolean @disableRotation = false) => throw null;
    }
    public static class ThingCategoryDefOf
    {
        public static global::Verse.ThingCategoryDef @StoneChunks;
    }
    public static class ThingDefOf
    {
        public static global::Verse.ThingDef @ChunkSlagSteel;
        public static global::Verse.ThingDef @Silver;
    }
    public class TradeShip : global::RimWorld.PassingShip, global::Verse.IThingHolder
    {
        public TradeShip() { }
        public TradeShip(global::RimWorld.TraderKindDef @def, global::RimWorld.Faction @faction = default) => throw null;
        public void @GenerateThings() => throw null;
        public global::Verse.ThingOwner @GetDirectlyHeldThings() => throw null;
    }
    public class TraderKindDef : global::Verse.Def
    {
        public TraderKindDef() { }
    }
    public class TrainableDef : global::Verse.Def
    {
        public TrainableDef() { }
    }
    public static class TrainableUtility
    {
        public static global::System.Collections.Generic.List<global::RimWorld.TrainableDef> @TrainableDefsInListOrder { get => throw null; }
    }
    public class Trait
    {
        public global::RimWorld.TraitDef @def;
        public Trait() { }
        public Trait(global::RimWorld.TraitDef @def, global::System.Int32 @degree = 0, global::System.Boolean @forced = false) => throw null;
    }
    public class TraitDef : global::Verse.Def
    {
        public global::System.Collections.Generic.List<global::RimWorld.TraitDegreeData> @degreeDatas;
        public TraitDef() { }
    }
    public class TraitDegreeData
    {
        public global::System.Int32 @degree;
        public global::System.String @label;
        public TraitDegreeData() { }
    }
    public class TraitSet
    {
        public global::System.Collections.Generic.List<global::RimWorld.Trait> @allTraits;
        public TraitSet() { }
        public void @GainTrait(global::RimWorld.Trait @trait, global::System.Boolean @suppressConflicts = false) => throw null;
        public void @RemoveTrait(global::RimWorld.Trait @trait, global::System.Boolean @unsuppressConflicts = false) => throw null;
    }
    public class WaterBodyTracker
    {
        public WaterBodyTracker() { }
        public global::System.Collections.Generic.List<global::Verse.WaterBody> @Bodies { get => throw null; }
    }
    public class WeatherManager
    {
        public global::Verse.WeatherDef @curWeather;
        public WeatherManager() { }
        public void @TransitionTo(global::Verse.WeatherDef @newWeather) => throw null;
    }
    public class XenotypeDef : global::Verse.Def
    {
        public XenotypeDef() { }
    }
}
namespace RimWorld.Planet
{
    public struct GlobalTargetInfo
    {
    }
    public struct PlanetTile
    {
    }
    public class World : global::Verse.IThingHolder, global::RimWorld.IIncidentTarget
    {
        public global::RimWorld.GameConditionManager @gameConditionManager;
        public World() { }
    }
    public class WorldObject
    {
        public WorldObject() { }
        public global::RimWorld.Faction @Faction { get => throw null; }
    }
    public class WorldSelector
    {
        public WorldSelector() { }
        public global::RimWorld.Planet.WorldObject @SingleSelectedObject { get => throw null; }
    }
}
namespace Verse
{
    public struct AcceptanceReport
    {
        public global::System.Boolean @Accepted { get => throw null; }
    }
    public class BodyDef : global::Verse.Def
    {
        public BodyDef() { }
        public global::System.Collections.Generic.List<global::Verse.BodyPartRecord> @AllParts { get => throw null; }
    }
    public class BodyPartDef : global::Verse.Def
    {
        public BodyPartDef() { }
    }
    public class BodyPartGroupDef : global::Verse.Def
    {
        public BodyPartGroupDef() { }
    }
    public class BodyPartRecord
    {
        public global::Verse.BodyPartDef @def;
        public BodyPartRecord() { }
    }
    public abstract class BuildableDef : global::Verse.Def
    {
        public BuildableDef() { }
        public global::System.Boolean @MadeFromStuff { get => throw null; }
    }
    public class Building : global::Verse.ThingWithComps
    {
        public Building() { }
    }
    public class CameraDriver : global::UnityEngine.MonoBehaviour
    {
        public CameraDriver() { }
        public global::Verse.IntVec3 @MapPosition { get => throw null; }
    }
    public static class CellFinder
    {
        public static global::Verse.IntVec3 @RandomClosewalkCellNear(global::Verse.IntVec3 @root, global::Verse.Map @map, global::System.Int32 @radius, global::System.Predicate<global::Verse.IntVec3> @extraValidator = default) => throw null;
    }
    public class CompProperties
    {
        public CompProperties() { }
    }
    public class Corpse : global::Verse.ThingWithComps, global::Verse.IThingHolder
    {
        public Corpse() { }
        public global::Verse.Pawn @InnerPawn { get => throw null; }
    }
    public static class Current
    {
        public static global::Verse.Game @Game { get => throw null; }
        public static global::Verse.ProgramState @ProgramState { get => throw null; }
    }
    public class DamageDef : global::Verse.Def
    {
        public DamageDef() { }
    }
    public struct DamageInfo
    {
    }
    public class DamageWorker
    {
        public DamageWorker() { }
        public class DamageResult
        {
            public DamageResult() { }
        }
    }
    public static class DebugSettings
    {
        public static global::System.Boolean @alwaysRareCatches;
        public static global::System.Boolean @enableRandomDiseases;
        public static global::System.Boolean @enableRandomMentalStates;
        public static global::System.Boolean @enableStoryteller;
        public static global::System.Boolean @fastCaravans;
        public static global::System.Boolean @fastCrafting;
        public static global::System.Boolean @fastLearning;
        public static global::System.Boolean @fastResearch;
        public static global::System.Boolean @godMode;
        public static global::System.Boolean @ignoreGravshipRange;
        public static global::System.Boolean @instantRecruit;
        public static global::System.Boolean @unlimitedPower;
    }
    public static class DebugViewSettings
    {
        public static global::System.Boolean @neverForceNormalSpeed;
    }
    public class Def : global::Verse.Editable
    {
        public global::System.String @defName;
        public global::System.String @label;
        public Def() { }
    }
    public static class DefDatabase<T> where T : global::Verse.Def
    {
        public static global::System.Collections.Generic.List<T> @AllDefsListForReading { get => throw null; }
        public static T @GetNamed(global::System.String @defName, global::System.Boolean @errorOnFail = true) => throw null;
        public static T @GetNamedSilentFail(global::System.String @defName) => throw null;
    }
    public class Designation
    {
        public global::Verse.LocalTargetInfo @target;
        public Designation() { }
    }
    public class DesignationDef : global::Verse.Def
    {
        public DesignationDef() { }
    }
    public class DesignationManager
    {
        public DesignationManager() { }
        public void @RemoveDesignation(global::Verse.Designation @des) => throw null;
        public global::System.Collections.Generic.IEnumerable<global::Verse.Designation> @SpawnedDesignationsOfDef(global::Verse.DesignationDef @def) => throw null;
    }
    public enum DestroyMode : byte { @Vanish = 0, @WillReplace = 1, @KillFinalize = 2, @KillFinalizeLeavingsOnly = 3, @Deconstruct = 4, @FailConstruction = 5, @Cancel = 6, @Refund = 7, @QuestLogic = 8 }
    public class Editable
    {
        public Editable() { }
    }
    public abstract class Entity
    {
        public Entity() { }
        public virtual global::System.String @LabelShort { get => throw null; }
    }
    public static class Find
    {
        public static global::Verse.CameraDriver @CameraDriver { get => throw null; }
        public static global::RimWorld.Selector @Selector { get => throw null; }
        public static global::RimWorld.Planet.World @World { get => throw null; }
        public static global::System.Collections.Generic.List<global::Verse.Map> @Maps { get => throw null; }
        public static global::Verse.Map @CurrentMap { get => throw null; }
        public static global::RimWorld.ResearchManager @ResearchManager { get => throw null; }
        public static global::RimWorld.Storyteller @Storyteller { get => throw null; }
        public static global::Verse.TickManager @TickManager { get => throw null; }
        public static global::RimWorld.FactionManager @FactionManager { get => throw null; }
        public static global::RimWorld.Planet.WorldSelector @WorldSelector { get => throw null; }
    }
    public class FogGrid
    {
        public FogGrid() { }
        public void @ClearAllFog() => throw null;
    }
    public class Game
    {
        public Game() { }
        public global::Verse.GameInfo @Info { get => throw null; }
    }
    public class GameConditionDef : global::Verse.Def
    {
        public GameConditionDef() { }
    }
    public class GameInfo
    {
        public global::System.Boolean @permadeathMode;
        public global::System.String @permadeathModeUniqueName;
        public GameInfo() { }
    }
    public class GasGrid
    {
        public GasGrid() { }
        public void @Debug_ClearAll() => throw null;
    }
    public static class GenCollection
    {
        public static global::System.Boolean @Any<T>(this global::System.Collections.Generic.List<T> @list, global::System.Predicate<T> @predicate) => throw null;
        public static T @FirstOrDefault<T>(this global::System.Collections.Generic.List<T> @list, global::System.Predicate<T> @predicate) => throw null;
    }
    public static class GenGrid
    {
        public static global::System.Boolean @InBounds(this global::Verse.IntVec3 @c, global::Verse.Map @map) => throw null;
    }
    public static class GenPlace
    {
        public static global::System.Boolean @TryPlaceThing(global::Verse.Thing @thing, global::Verse.IntVec3 @center, global::Verse.Map @map, global::Verse.ThingPlaceMode @mode, global::System.Action<global::Verse.Thing, global::System.Int32> @placedAction = default, global::System.Predicate<global::Verse.IntVec3> @extraValidator = default, global::Verse.Rot4? @rot = default, global::System.Int32 @squareRadius = 1) => throw null;
    }
    public static class GenSpawn
    {
        public static global::Verse.Thing @Spawn(global::Verse.Thing @newThing, global::Verse.IntVec3 @loc, global::Verse.Map @map, global::Verse.WipeMode @wipeMode = (global::Verse.WipeMode)(0)) => throw null;
    }
    public class Gene
    {
        public Gene() { }
    }
    public class GeneDef : global::Verse.Def
    {
        public GeneDef() { }
    }
    public static class GridsUtility
    {
        public static global::System.Boolean @Fogged(this global::Verse.IntVec3 @c, global::Verse.Map @map) => throw null;
        public static global::RimWorld.Mineable @GetFirstMineable(this global::Verse.IntVec3 @c, global::Verse.Map @map) => throw null;
    }
    public static class HealthUtility
    {
        public static void @DamageUntilDowned(global::Verse.Pawn @p, global::System.Boolean @allowBleedingWounds = true, global::Verse.DamageDef @damage = default, global::Verse.ThingDef @sourceDef = default, global::Verse.BodyPartGroupDef @bodyGroupDef = default) => throw null;
    }
    public class Hediff
    {
        public global::Verse.HediffDef @def;
        public Hediff() { }
        public virtual global::System.Single @Severity { set { } }
        public global::Verse.BodyPartRecord @Part { get => throw null; }
    }
    public class HediffDef : global::Verse.Def
    {
        public global::System.Boolean @chronic;
        public global::System.Boolean @everCurableByItem;
        public global::System.Type @hediffClass;
        public global::System.Boolean @isBad;
        public global::System.Boolean @makesSickThought;
        public global::System.Boolean @tendable;
        public HediffDef() { }
    }
    public class HediffSet
    {
        public global::System.Collections.Generic.List<global::Verse.Hediff> @hediffs;
        public HediffSet() { }
        public global::System.Boolean @PartOrAnyAncestorHasDirectlyAddedParts(global::Verse.BodyPartRecord @part) => throw null;
    }
    public class HediffWithComps : global::Verse.Hediff
    {
        public HediffWithComps() { }
    }
    public class HediffWithParents : global::Verse.HediffWithComps
    {
        public HediffWithParents() { }
    }
    public class Hediff_AddedPart : global::Verse.Hediff_Implant
    {
        public Hediff_AddedPart() { }
    }
    public class Hediff_Implant : global::Verse.HediffWithComps
    {
        public Hediff_Implant() { }
    }
    public class Hediff_Injury : global::Verse.HediffWithComps
    {
        public Hediff_Injury() { }
    }
    public class Hediff_MissingPart : global::Verse.HediffWithComps
    {
        public Hediff_MissingPart() { }
    }
    public class Hediff_Pregnant : global::Verse.HediffWithParents
    {
        public Hediff_Pregnant() { }
    }
    public interface IThingHolder
    {
    }
    public struct IntVec3
    {
        public global::System.Boolean @IsValid { get => throw null; }
    }
    public class ListerBuildings
    {
        public global::System.Collections.Generic.List<global::Verse.Building> @allBuildingsColonist;
        public ListerBuildings() { }
    }
    public class ListerThings
    {
        public ListerThings() { }
        public global::System.Collections.Generic.List<global::Verse.Thing> @AllThings { get => throw null; }
        public global::System.Collections.Generic.List<global::Verse.Thing> @ThingsInGroup(global::Verse.ThingRequestGroup @group) => throw null;
        public global::System.Collections.Generic.List<global::Verse.Thing> @ThingsOfDef(global::Verse.ThingDef @def) => throw null;
    }
    public struct LocalTargetInfo
    {
        public global::Verse.Thing @Thing { get => throw null; }
        public global::Verse.IntVec3 @Cell { get => throw null; }
    }
    public static class Log
    {
        public static void @ErrorOnce(global::System.String @text, global::System.Int32 @key) => throw null;
        public static void @Warning(global::System.String @text) => throw null;
    }
    public static class LongEventHandler
    {
        public static global::System.Boolean @AnyEventNowOrWaiting { get => throw null; }
    }
    public class Map : global::RimWorld.IIncidentTarget, global::Verse.IThingHolder
    {
        public global::Verse.DesignationManager @designationManager;
        public global::Verse.FogGrid @fogGrid;
        public global::RimWorld.GameConditionManager @gameConditionManager;
        public global::Verse.GasGrid @gasGrid;
        public global::Verse.ListerBuildings @listerBuildings;
        public global::RimWorld.ListerBuildingsRepairable @listerBuildingsRepairable;
        public global::RimWorld.ListerFilthInHomeArea @listerFilthInHomeArea;
        public global::Verse.ListerThings @listerThings;
        public global::Verse.MapPawns @mapPawns;
        public global::RimWorld.PassingShipManager @passingShipManager;
        public global::Verse.PollutionGrid @pollutionGrid;
        public global::Verse.SandGrid @sandGrid;
        public global::Verse.SnowGrid @snowGrid;
        public global::RimWorld.WaterBodyTracker @waterBodyTracker;
        public global::RimWorld.WeatherManager @weatherManager;
        public Map() { }
        public global::Verse.IntVec3 @Center { get => throw null; }
        public global::System.Collections.Generic.IEnumerable<global::Verse.IntVec3> @AllCells { get => throw null; }
        public global::System.Boolean @IsPlayerHome { get => throw null; }
    }
    public class MapPawns
    {
        public MapPawns() { }
        public global::System.Collections.Generic.List<global::Verse.Pawn> @FreeColonists { get => throw null; }
        public global::System.Collections.Generic.IReadOnlyList<global::Verse.Pawn> @AllPawnsSpawned { get => throw null; }
        public global::System.Collections.Generic.List<global::Verse.Pawn> @FreeColonistsSpawned { get => throw null; }
        public global::System.Collections.Generic.List<global::Verse.Pawn> @PrisonersOfColonySpawned { get => throw null; }
    }
    public class MessageTypeDef : global::Verse.Def
    {
        public MessageTypeDef() { }
    }
    public static class Messages
    {
        public static void @Message(global::System.String @text, global::Verse.MessageTypeDef @def, global::System.Boolean @historical = true) => throw null;
    }
    public static class ModsConfig
    {
        public static global::System.Boolean @RoyaltyActive { get => throw null; }
        public static global::System.Boolean @IdeologyActive { get => throw null; }
        public static global::System.Boolean @BiotechActive { get => throw null; }
        public static global::System.Boolean @AnomalyActive { get => throw null; }
        public static global::System.Boolean @OdysseyActive { get => throw null; }
    }
    public class Pawn : global::Verse.ThingWithComps, global::Verse.IThingHolder
    {
        public global::RimWorld.Pawn_AbilityTracker @abilities;
        public global::Verse.Pawn_AgeTracker @ageTracker;
        public global::RimWorld.Pawn_ApparelTracker @apparel;
        public global::Verse.Pawn_CarryTracker @carryTracker;
        public global::Verse.Pawn_EquipmentTracker @equipment;
        public global::RimWorld.Pawn_GeneTracker @genes;
        public global::RimWorld.Pawn_GuestTracker @guest;
        public global::Verse.Pawn_HealthTracker @health;
        public global::RimWorld.Pawn_IdeoTracker @ideo;
        public global::Verse.Pawn_InventoryTracker @inventory;
        public global::Verse.AI.Pawn_MindState @mindState;
        public global::RimWorld.Pawn_NeedsTracker @needs;
        public global::RimWorld.Pawn_PsychicEntropyTracker @psychicEntropy;
        public global::RimWorld.Pawn_RelationsTracker @relations;
        public global::RimWorld.Pawn_RoyaltyTracker @royalty;
        public global::RimWorld.Pawn_SkillTracker @skills;
        public global::Verse.Pawn_StanceTracker @stances;
        public global::RimWorld.Pawn_StoryTracker @story;
        public global::RimWorld.Pawn_TrainingTracker @training;
        public Pawn() { }
        public global::Verse.RaceProperties @RaceProps { get => throw null; }
        public global::System.Boolean @Downed { get => throw null; }
        public global::System.Boolean @Dead { get => throw null; }
        public global::System.Boolean @InMentalState { get => throw null; }
        public global::System.Boolean @IsPrisonerOfColony { get => throw null; }
        public global::System.Boolean @HasPsylink { get => throw null; }
        public global::RimWorld.CompOverseerSubject @OverseerSubject { get => throw null; }
        public global::System.Boolean @CanTradeNow { get => throw null; }
    }
    public static class PawnGenerator
    {
        public static global::Verse.Pawn @GeneratePawn(global::Verse.PawnKindDef @kindDef, global::RimWorld.Faction @faction = default, global::RimWorld.Planet.PlanetTile? @tile = default) => throw null;
    }
    public class PawnKindDef : global::Verse.Def
    {
        public PawnKindDef() { }
        public global::Verse.RaceProperties @RaceProps { get => throw null; }
    }
    public class Pawn_AgeTracker
    {
        public global::System.Single @growthPoints;
        public Pawn_AgeTracker() { }
        public global::System.Int32 @AgeBiologicalYears { get => throw null; }
        public global::System.Int64 @AgeBiologicalTicks { get => throw null; set { } }
        public global::System.Int64 @AdultMinAgeTicks { get => throw null; }
        public global::System.Boolean @Adult { get => throw null; }
        public global::System.Boolean @AtMaxGrowthTier { get => throw null; }
    }
    public class Pawn_CarryTracker : global::Verse.IThingHolder
    {
        public Pawn_CarryTracker() { }
        public global::Verse.Thing @CarriedThing { get => throw null; }
    }
    public class Pawn_EquipmentTracker : global::Verse.IThingHolder
    {
        public global::Verse.Pawn @pawn;
        public Pawn_EquipmentTracker() { }
        public global::System.Collections.Generic.List<global::Verse.ThingWithComps> @AllEquipmentListForReading { get => throw null; }
        public void @DropAllEquipment(global::Verse.IntVec3 @pos, global::System.Boolean @forbid = true, global::System.Boolean @rememberPrimary = false) => throw null;
    }
    public class Pawn_HealthTracker
    {
        public global::Verse.HediffSet @hediffSet;
        public Pawn_HealthTracker() { }
        public global::Verse.Hediff @AddHediff(global::Verse.HediffDef @def, global::Verse.BodyPartRecord @part = default, global::Verse.DamageInfo? @dinfo = default, global::Verse.DamageWorker.DamageResult @result = default) => throw null;
        public void @RemoveHediff(global::Verse.Hediff @hediff) => throw null;
        public void @RestorePart(global::Verse.BodyPartRecord @part, global::Verse.Hediff @diffException = default, global::System.Boolean @checkStateChange = true) => throw null;
    }
    public class Pawn_InventoryTracker : global::Verse.IThingHolder
    {
        public global::Verse.ThingOwner<global::Verse.Thing> @innerContainer;
        public Pawn_InventoryTracker() { }
        public global::System.Int32 @Count(global::Verse.ThingDef @def) => throw null;
    }
    public class Pawn_StanceTracker
    {
        public global::RimWorld.StunHandler @stunner;
        public Pawn_StanceTracker() { }
    }
    public static class PlayDataLoader
    {
        public static global::System.Boolean @Loaded { get => throw null; }
    }
    public class PollutionGrid
    {
        public PollutionGrid() { }
        public global::System.Boolean @IsPolluted(global::Verse.IntVec3 @cell) => throw null;
        public void @SetPolluted(global::Verse.IntVec3 @cell, global::System.Boolean @isPolluted, global::System.Boolean @silent = false) => throw null;
    }
    public static class Prefs
    {
        public static global::System.Boolean @DevMode { get => throw null; set { } }
    }
    public enum ProgramState : byte { @Entry = 0, @MapInitializing = 1, @Playing = 2 }
    public class RaceProperties
    {
        public global::Verse.BodyDef @body;
        public RaceProperties() { }
        public global::System.Boolean @Humanlike { get => throw null; }
        public global::System.Boolean @Animal { get => throw null; }
        public global::System.Boolean @IsMechanoid { get => throw null; }
    }
    public class RecipeDef : global::Verse.Def
    {
        public global::Verse.HediffDef @addsHediff;
        public global::System.Collections.Generic.List<global::Verse.BodyPartDef> @appliedOnFixedBodyParts;
        public RecipeDef() { }
    }
    public class ResearchProjectDef : global::Verse.Def
    {
        public global::System.Collections.Generic.List<global::Verse.ResearchProjectDef> @hiddenPrerequisites;
        public global::System.Collections.Generic.List<global::Verse.ResearchProjectDef> @prerequisites;
        public ResearchProjectDef() { }
        public global::System.Boolean @IsFinished { get => throw null; }
        public global::System.Int32 @TechprintCount { get => throw null; }
        public global::System.Int32 @TechprintsApplied { get => throw null; }
        public global::System.Boolean @TechprintRequirementMet { get => throw null; }
    }
    public struct Rot4
    {
    }
    public class SandGrid
    {
        public SandGrid() { }
        public void @SetDepth(global::Verse.IntVec3 @c, global::System.Single @newDepth) => throw null;
    }
    public class SimpleCurve
    {
        public SimpleCurve() { }
    }
    public class SnowGrid
    {
        public SnowGrid() { }
        public void @SetDepth(global::Verse.IntVec3 @c, global::System.Single @newDepth) => throw null;
    }
    public class StuffProperties
    {
        public StuffProperties() { }
        public global::System.Boolean @CanMake(global::Verse.BuildableDef @t) => throw null;
    }
    public class Thing : global::Verse.Entity
    {
        public global::Verse.ThingDef @def;
        public global::System.Int32 @stackCount;
        public Thing() { }
        public virtual global::System.Int32 @HitPoints { get => throw null; set { } }
        public global::System.Int32 @MaxHitPoints { get => throw null; }
        public global::System.Boolean @Destroyed { get => throw null; }
        public global::System.Boolean @Spawned { get => throw null; }
        public global::Verse.Map @Map { get => throw null; }
        public global::Verse.Map @MapHeld { get => throw null; }
        public global::Verse.IntVec3 @Position { get => throw null; }
        public global::Verse.IntVec3 @PositionHeld { get => throw null; }
        public global::Verse.IThingHolder @ParentHolder { get => throw null; }
        public global::RimWorld.Faction @Faction { get => throw null; }
        public global::Verse.ThingDef @Stuff { get => throw null; }
        public virtual void @Destroy(global::Verse.DestroyMode @mode = (global::Verse.DestroyMode)(0)) => throw null;
        public void @DirtyMapMesh(global::Verse.Map @map) => throw null;
        public virtual void @Kill(global::Verse.DamageInfo? @dinfo = default, global::Verse.Hediff @exactCulprit = default) => throw null;
        public virtual void @SetFaction(global::RimWorld.Faction @newFaction, global::Verse.Pawn @recruiter = default) => throw null;
        public virtual global::Verse.Thing @SplitOff(global::System.Int32 @count) => throw null;
    }
    public enum ThingCategory : byte { @None = 0, @Pawn = 1, @Item = 2, @Building = 3, @Plant = 4, @Projectile = 5, @Filth = 6, @Gas = 7, @Attachment = 8, @Mote = 9, @Ethereal = 10, @PsychicEmitter = 11 }
    public class ThingCategoryDef : global::Verse.Def
    {
        public ThingCategoryDef() { }
    }
    public abstract class ThingComp
    {
        public ThingComp() { }
    }
    public static class ThingCompUtility
    {
        public static T @TryGetComp<T>(this global::Verse.Thing @thing) where T : global::Verse.ThingComp => throw null;
    }
    public abstract class ThingComp_VacuumAware : global::Verse.ThingComp
    {
        public ThingComp_VacuumAware() { }
    }
    public class ThingDef : global::Verse.BuildableDef
    {
        public global::Verse.ThingCategory @category;
        public global::RimWorld.PlantProperties @plant;
        public global::System.Int32 @stackLimit;
        public global::Verse.StuffProperties @stuffProps;
        public global::System.Collections.Generic.List<global::Verse.ThingCategoryDef> @thingCategories;
        public global::System.Boolean @useHitPoints;
        public ThingDef() { }
        public global::System.Boolean @Minifiable { get => throw null; }
    }
    public static class ThingMaker
    {
        public static global::Verse.Thing @MakeThing(global::Verse.ThingDef @def, global::Verse.ThingDef @stuff = default) => throw null;
    }
    public abstract class ThingOwner
    {
        public ThingOwner() { }
        public virtual global::System.Boolean @TryAdd(global::Verse.Thing @item, global::System.Boolean @canMergeWithExistingStacks = true) => throw null;
    }
    public class ThingOwner<T> : global::Verse.ThingOwner where T : global::Verse.Thing
    {
        public ThingOwner() { }
        public global::System.Collections.Generic.List<T>.Enumerator @GetEnumerator() => throw null;
    }
    public enum ThingPlaceMode : byte { @Direct = 0, @Near = 1, @Radius = 2 }
    public enum ThingRequestGroup : byte { @Undefined = 0, @Nothing = 1, @Everything = 2, @HaulableEver = 3, @HaulableAlways = 4, @FoodSource = 5, @MechCharger = 6, @FoodSourceNotPlantOrTree = 7, @Corpse = 8, @Blueprint = 9, @BuildingArtificial = 10, @BuildingFrame = 11, @Pawn = 12, @PotentialBillGiver = 13, @Medicine = 14, @Filth = 15, @AttackTarget = 16, @Weapon = 17, @Apparel = 18, @Refuelable = 19, @Styleable = 20, @HaulableEverOrMinifiable = 21, @Drug = 22, @Shell = 23, @HarvestablePlant = 24, @Fire = 25, @Bed = 26, @Plant = 27, @NonStumpPlant = 28, @WasteProducer = 29, @Book = 30, @HoldingPlatformTarget = 31, @PsychicRitualSpot = 32, @EntityHolder = 33, @SubstructureFootprint = 34, @PassengerShuttle = 35, @Fish = 36, @Construction = 37, @HasGUIOverlay = 38, @MinifiedThing = 39, @Grave = 40, @Art = 41, @ThingHolder = 42, @ActiveTransporter = 43, @Transporter = 44, @LongRangeMineralScanner = 45, @AffectsSky = 46, @WindSource = 47, @AlwaysFlee = 48, @ResearchBench = 49, @Facility = 50, @AffectedByFacilities = 51, @CreatesInfestations = 52, @WithCustomRectForSelector = 53, @ProjectileInterceptor = 54, @ConditionCauser = 55, @MusicalInstrument = 56, @MusicSource = 57, @Throne = 58, @FoodDispenser = 59, @Projectile = 60, @Chunk = 61, @MeditationFocus = 62, @Seed = 63, @DryadSpawner = 64, @Studiable = 65, @Suppressable = 66, @ActionDelay = 67, @MechGestator = 68, @GenepackHolder = 69, @Dissolving = 70, @SubcoreScanner = 71, @BossgroupCaller = 72, @WakeUpDormant = 73, @Atomizer = 74, @PowerTrader = 75, @MapPortal = 76, @BuildingGroundSpawner = 77, @Hackable = 78, @Door = 79, @CostProvider = 80, @ApparelSource = 81 }
    public class ThingWithComps : global::Verse.Thing
    {
        public ThingWithComps() { }
        public global::System.Collections.Generic.List<global::Verse.ThingComp> @AllComps { get => throw null; }
    }
    public class TickManager
    {
        public TickManager() { }
        public global::System.Int32 @TicksGame { get => throw null; }
        public global::System.Boolean @Paused { get => throw null; }
        public void @DebugSetTicksGame(global::System.Int32 @newTicksGame) => throw null;
        public void @DoSingleTick() => throw null;
    }
    public class WaterBody
    {
        public WaterBody() { }
        public global::System.Boolean @HasFish { get => throw null; }
        public global::System.Single @Population { set { } }
        public global::System.Single @MaxPopulation { get => throw null; }
    }
    public class WeatherDef : global::Verse.Def
    {
        public WeatherDef() { }
    }
    public enum WipeMode : int { @Vanish = 0, @FullRefund = 1, @VanishOrMoveAside = 2 }
}
namespace Verse.AI
{
    public enum LocomotionUrgency : byte { @None = 0, @Amble = 1, @Walk = 2, @Jog = 3, @Sprint = 4 }
    public class MentalState
    {
        public MentalState() { }
        public void @RecoverFromState() => throw null;
    }
    public class MentalStateHandler
    {
        public MentalStateHandler() { }
        public global::Verse.AI.MentalState @CurState { get => throw null; }
    }
    public class Pawn_MindState
    {
        public global::RimWorld.InspirationHandler @inspirationHandler;
        public global::Verse.AI.MentalStateHandler @mentalStateHandler;
        public Pawn_MindState() { }
    }
}
namespace Verse.AI.Group
{
    public class Lord
    {
        public Lord() { }
        public void @Notify_PawnLost(global::Verse.Pawn @pawn, global::Verse.AI.Group.PawnLostCondition @cond, global::Verse.DamageInfo? @dinfo = default) => throw null;
    }
    public abstract class LordJob
    {
        public LordJob() { }
    }
    public class LordJob_ExitMapBest : global::Verse.AI.Group.LordJob
    {
        public LordJob_ExitMapBest() { }
        public LordJob_ExitMapBest(global::Verse.AI.LocomotionUrgency @locomotion, global::System.Boolean @canDig = false, global::System.Boolean @canDefendSelf = false) => throw null;
    }
    public static class LordMaker
    {
        public static global::Verse.AI.Group.Lord @MakeNewLord(global::RimWorld.Faction @faction, global::Verse.AI.Group.LordJob @lordJob, global::Verse.Map @map, global::System.Collections.Generic.IEnumerable<global::Verse.Pawn> @startingPawns = default) => throw null;
    }
    public static class LordUtility
    {
        public static global::Verse.AI.Group.Lord @GetLord(this global::Verse.Pawn @p) => throw null;
    }
    public enum PawnLostCondition : byte { @Undefined = 0, @Vanished = 1, @Incapped = 2, @Killed = 3, @MadePrisoner = 4, @ChangedFaction = 5, @ExitedMap = 6, @LeftVoluntarily = 7, @Drafted = 8, @ForcedToJoinOtherLord = 9, @ForcedByPlayerAction = 10, @ForcedByQuest = 11, @NoLongerEnteringTransportPods = 12, @MadeSlave = 13, @InMentalState = 14, @LordRejected = 15 }
}
