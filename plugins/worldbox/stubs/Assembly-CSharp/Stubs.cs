// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public class Achievement : global::Asset
{
    public global::System.Collections.Generic.List<global::BaseUnlockableAsset> @unlock_assets;
    public Achievement() { }
}
public class AchievementLibrary : global::AssetLibrary<global::Achievement>
{
    public AchievementLibrary() { }
}
public class Actor : global::BaseSimObject, global::ILoadable<global::ActorData>
{
    public global::City @city;
    public global::ActorEquipment @equipment;
    public Actor() { }
    public global::System.Boolean @addTrait(global::ActorTrait @pTrait, global::System.Boolean @pRemoveOpposites = false) => throw null;
    public global::System.Boolean @canEditEquipment() => throw null;
    public void @clearTraits() => throw null;
    public global::System.Int32 @getAge() => throw null;
    public global::System.Int32 @getHappiness() => throw null;
    public global::System.Int32 @getMana() => throw null;
    public global::System.Int32 @getMaxNutrition() => throw null;
    public global::System.Int32 @getNutrition() => throw null;
    public global::System.Int32 @getStamina() => throw null;
    public global::System.Boolean @hasTrait(global::System.String @pTraitID) => throw null;
    public global::System.Boolean @isCityLeader() => throw null;
    public global::System.Boolean @isKing() => throw null;
    public void @joinCity(global::City @pCity) => throw null;
    public void @removeTrait(global::System.String @pTraitID) => throw null;
    public global::System.Boolean @removeTrait(global::ActorTrait @pTrait) => throw null;
    public void @setHappiness(global::System.Int32 @pValue, global::System.Boolean @pClamp = true) => throw null;
    public void @setMana(global::System.Int32 @pValue, global::System.Boolean @pClamp = true) => throw null;
    public void @setMaxHappiness() => throw null;
    public void @setMaxMana() => throw null;
    public void @setMaxStamina() => throw null;
    public void @setNutrition(global::System.Int32 @pVal, global::System.Boolean @pClamp = true) => throw null;
    public void @setStamina(global::System.Int32 @pValue, global::System.Boolean @pClamp = true) => throw null;
    public void @stopBeingWarrior() => throw null;
}
public class ActorData : global::BaseObjectData
{
    public ActorData() { }
    public global::System.Int32 @renown { get => throw null; set { } }
    public global::System.Int32 @kills { get => throw null; set { } }
    public global::System.Int32 @age_overgrowth { get => throw null; set { } }
    public global::System.Int32 @loot { get => throw null; set { } }
    public global::System.Int32 @money { get => throw null; set { } }
    public global::System.Int32 @level { get => throw null; set { } }
    public global::System.Int32 @experience { set { } }
}
public class ActorEquipment
{
    public ActorEquipment() { }
    public global::ActorEquipmentSlot @getSlot(global::EquipmentType @pType) => throw null;
    public void @setItem(global::Item @pItem, global::Actor @pActor) => throw null;
}
public class ActorEquipmentSlot
{
    public ActorEquipmentSlot() { }
    public global::System.Boolean @isEmpty() => throw null;
    public void @takeAwayItem() => throw null;
}
public class ActorManager : global::SimSystemManager<global::Actor, global::ActorData>
{
    public ActorManager() { }
}
public class ActorTrait : global::BaseTrait<global::ActorTrait>
{
    public ActorTrait() { }
}
public class ActorTraitLibrary : global::BaseTraitLibrary<global::ActorTrait>
{
    public ActorTraitLibrary() { }
}
public abstract class Asset
{
    public global::System.String @id;
    public Asset() { }
}
public abstract class AssetLibrary<T> : global::BaseAssetLibrary where T : global::Asset
{
    public global::System.Collections.Generic.List<T> @list;
    public AssetLibrary() { }
    public virtual T @get(global::System.String @pID) => throw null;
}
public class AssetManager
{
    public static global::AchievementLibrary @achievements;
    public static global::WorldAgeLibrary @era_library;
    public static global::ItemLibrary @items;
    public static global::ResourceLibrary @resources;
    public static global::ActorTraitLibrary @traits;
    public AssetManager() { }
}
public abstract class BaseAssetLibrary
{
    public BaseAssetLibrary() { }
}
public class BaseAugmentationAsset : global::BaseUnlockableAsset
{
    public BaseAugmentationAsset() { }
}
public class BaseLibraryWithUnlockables<T> : global::AssetLibrary<T> where T : global::BaseUnlockableAsset
{
    public BaseLibraryWithUnlockables() { }
}
public abstract class BaseObjectData : global::BaseSystemData
{
    public BaseObjectData() { }
}
public class BaseSimObject : global::NanoObject
{
    public global::Kingdom @kingdom;
    public BaseSimObject() { }
    public global::System.Int32 @getHealth() => throw null;
    public global::System.Int32 @getMaxHealth() => throw null;
    public void @setHealth(global::System.Int32 @pValue, global::System.Boolean @pClamp = true) => throw null;
    public virtual void @setStatsDirty() => throw null;
}
public abstract class BaseSystemData
{
    public BaseSystemData() { }
}
public abstract class BaseSystemManager
{
    public BaseSystemManager() { }
}
public class BaseTraitLibrary<T> : global::BaseLibraryWithUnlockables<T> where T : global::BaseTrait<T>
{
    public BaseTraitLibrary() { }
}
public class BaseTrait<TTrait> : global::BaseAugmentationAsset where TTrait : global::BaseTrait<TTrait>
{
    public BaseTrait() { }
}
public class BaseUnlockableAsset : global::Asset
{
    public global::System.Boolean @needs_to_be_explored;
    public global::System.Boolean @unlocked_with_achievement;
    public BaseUnlockableAsset() { }
}
public class City : global::MetaObject<global::CityData>, global::ILoadable<global::CityData>
{
    public global::Actor @leader;
    public City() { }
    public global::System.Int32 @addResourcesToRandomStockpile(global::System.String @pResourceID, global::System.Int32 @pAmount = 1) => throw null;
    public global::System.Int32 @getResourcesAmount(global::System.String @pResourceID) => throw null;
    public global::System.Boolean @hasLeader() => throw null;
    public global::System.Boolean @hasStorages() => throw null;
    public void @removeLeader() => throw null;
    public void @setLeader(global::Actor @pActor, global::System.Boolean @pNew) => throw null;
    public void @takeResource(global::System.String @pResourceID, global::System.Int32 @pAmount) => throw null;
}
public class CityData : global::MetaObjectData
{
    public CityData() { }
}
public class CityManager : global::MetaSystemManager<global::City, global::CityData>
{
    public CityManager() { }
}
public class Config
{
    public static global::System.Boolean @autosaves;
    public static global::System.Boolean @game_loaded;
    public static global::WorldTimeScaleAsset @time_scale_asset;
    public Config() { }
    public static global::System.Boolean @worldLoading { get => throw null; }
}
public abstract class CoreSystemManager<TObject, TData> : global::SystemManager<TObject, TData> where TObject : global::CoreSystemObject<TData>, new() where TData : global::BaseSystemData, new()
{
    public global::System.Collections.Generic.List<TObject> @list;
    public CoreSystemManager() { }
}
public abstract class CoreSystemObject<TData> : global::NanoObject, global::ILoadable<TData> where TData : global::BaseSystemData
{
    public CoreSystemObject() { }
}
public class DebugConfig : global::UnityEngine.MonoBehaviour
{
    public DebugConfig() { }
    public static global::System.Boolean @isOn(global::DebugOption @pOption) => throw null;
    public static void @setOption(global::DebugOption @pOption, global::System.Boolean @pVal, global::System.Boolean @pUpdateSpecialSettings = true) => throw null;
}
public enum DebugOption : int { @Nothing = 0, @DisablePremium = 1, @TestAds = 2, @Connections = 3, @LastPath = 4, @CursorChunk = 5, @Region = 6, @ConnectedZones = 7, @RegionNeighbours = 8, @CityZones = 9, @Chunks = 10, @ChunksDirty = 11, @RegionsDirty = 12, @CityPlaces = 13, @CitySettleCalc = 14, @ChunkEdges = 15, @ChunkBounds = 16, @PathRegions = 17, @ActivePaths = 18, @Greg = 19, @Graphy = 20, @UnlockAllTraits = 21, @UnlockAllEquipment = 22, @UnlockAllGenes = 23, @UnlockAllActors = 24, @UnlockAllPlots = 25, @Buildings = 26, @FastSpawn = 27, @UltraFastSpawn = 28, @SonicSpeed = 29, @KillAllUnitsOnLoad = 30, @PauseOnStart = 31, @MemoryCaptureOnClearWorld = 32, @ExportAssetLibraries = 33, @GenerateGameplayReport = 34, @PauseDrops = 35, @PauseEffects = 36, @DebugZones = 37, @TargetedBy = 38, @DrawCitizenJobIcons = 39, @DrawCitizenJobIconsAll = 40, @CitizenJobFireman = 41, @CitizenJobBuilder = 42, @CitizenJobGathererBushes = 43, @CitizenJobGathererHerbs = 44, @CitizenJobGathererHoney = 45, @CitizenJobFarmer = 46, @CitizenJobHunter = 47, @CitizenJobWoodcutter = 48, @CitizenJobMiner = 49, @CitizenJobMinerDeposit = 50, @CitizenJobRoadBuilder = 51, @CitizenJobCleaner = 52, @CitizenJobManureCleaner = 53, @CitizenJobAttacker = 54, @UnitsInside = 55, @UnitKingdoms = 56, @SystemUnitPathfinding = 57, @SystemZoneGrowth = 58, @SystemBuildTick = 59, @SystemCityPlaceFinder = 60, @SystemWorldBehaviours = 61, @SystemProduceNewCitizens = 62, @SystemCheckUnitAction = 63, @SystemUpdateUnits = 64, @SystemUpdateBuildings = 65, @SystemRedrawMap = 66, @SystemUpdateCities = 67, @SystemCityTasks = 68, @AddJobManagerSkips = 69, @ProKing = 70, @ProLeader = 71, @ProUnit = 72, @ProWarrior = 73, @SystemUpdateDirtyChunks = 74, @DisplayUnitTiles = 75, @UseGlobalPathLock = 76, @ConstructionTiles = 77, @SystemMusic = 78, @RenderBigItems = 79, @RenderFavoriteFoods = 80, @RenderHoldingResources = 81, @ShowMushInfection = 82, @ShowPlagueInfection = 83, @ShowZombieInfection = 84, @ShowCursed = 85, @ShowPopulationTotal = 86, @ShowDragonTargetting = 87, @ShowGodFingerTargetting = 88, @ShowSwimToIslandLogic = 89, @RenderMapRegionEdges = 90, @SystemUpdateUnitAnimation = 91, @RenderIslands = 92, @RenderConnectedIslands = 93, @RenderIslandsTileCorners = 94, @RenderIslandCenterRegions = 95, @RenderRegionOutsideRegionCorners = 96, @RenderIslandsInsideRegionCorners = 97, @ShowAmountNearArmy = 98, @ShowWarriorsCityText = 99, @ShowFoodCityText = 100, @ShowCityWeaponsText = 101, @RenderCityDangerZones = 102, @RenderCityCenterZones = 103, @RenderCityFarmPlaces = 104, @PossibleCityReach = 105, @RenderVisibleZones = 106, @ArrowsUnitsAttackTargets = 107, @ArrowUnitsBehActorTarget = 108, @ArrowsUnitsPaths = 109, @ArrowsUnitsNavigationTargets = 110, @ArrowsUnitsHeight = 111, @ArrowsUnitsFavoritesOnly = 112, @ArrowsUnitsNextStepPosition = 113, @ArrowsUnitsNextStepTile = 114, @ArrowsUnitsCurrentPosition = 115, @ArrowsOnlyForCursorCities = 116, @CursorUnitAttackRange = 117, @CursorUnitSize = 118, @CursorUnitAttackChunks = 119, @CursorCityZoneRange = 120, @CursorEnemyFinderChunks = 121, @KingdomDrawAttackTarget = 122, @CivDrawSettleTarget = 123, @CivDrawCityClaimZone = 124, @KingdomHeads = 125, @ActorGizmosBoatTaxiRequestTargets = 126, @ActorGizmosBoatTaxiTarget = 127, @SystemCheckGoodForBoat = 128, @MakeUnitsFollowCursor = 129, @SystemSplitAstar = 130, @ParallelJobsUpdater = 131, @ParallelChunks = 132, @ChunkBatches = 133, @UseCacheForRegionPath = 134, @FastCultures = 135, @CityFastZonesGrowth = 136, @FmodZones = 137, @CityInfiniteResources = 138, @CityFastConstruction = 139, @CityFastUpgrades = 140, @CityFastPopGrowth = 141, @CityUnlimitedHouses = 142, @CityUnlimitedZoneRange = 143, @UnitsAlwaysFast = 144, @OverlaySoundsAttached = 145, @OverlaySounds = 146, @OverlaySoundsActive = 147, @OverlayActorCivs = 148, @OverlayBoatTransport = 149, @OverlayActorMobs = 150, @OverlayCursorActor = 151, @OverlayActorFavoritesOnly = 152, @OverlayActorGroupLeaderOnly = 153, @OverlayArmies = 154, @OverlayCivBuildings = 155, @OverlayTrees = 156, @OverlayPlants = 157, @OverlayOtherBuildings = 158, @OverlayCity = 159, @OverlayCityTasks = 160, @OverlayKingdom = 161, @BoatPassengerLines = 162, @BuildingResidents = 163, @Lovers = 164, @ShowMoneyIcons = 165, @ShowKingdomIcons = 166, @DeadUnits = 167, @DrawBadLinksDiag = 168, @UseCameraAspect = 169, @ScaleEffectEnabled = 170, @LavaGlow = 171, @TesterLibs = 172, @ShowLayoutGroupGrid = 173, @ShowHiddenStats = 174, @OverrideUnitShooting = 175, @OverrideUnitWalking = 176, @IgnoreDamage = 177, @DebugTooltipUI = 178, @DebugTooltipActorAI = 179, @DebugCityReproduction = 180, @DebugPowerBarTooltipTaxonomy = 181, @DebugPowerBarTooltipStartingCivMetas = 182, @DebugPowerBarTooltipSpeciesTraits = 183, @DebugTownPlans = 184, @InspectObjectsOnClick = 185, @BenchAiEnabled = 186, @ArtForceSkinLeader = 187, @ArtForceSkinKing = 188, @ArtForceSkinWarrior = 189, @ArtForceSkinBaby = 190, @DebugFocusUnitTasks = 191, @DebugUnitHotkeys = 192, @DebugWindowHotkeys = 193, @DebugMonolith = 194, @DebugButton = 195, @ControlledUnitsAttackRaycast = 196, @GenerateNewMapOnMapLoadingError = 197, @DebugIdleSounds = 198 }
public class EquipmentAsset : global::ItemAsset
{
    public EquipmentAsset() { }
}
public enum EquipmentType : int { @Weapon = 0, @Helmet = 1, @Armor = 2, @Boots = 3, @Ring = 4, @Amulet = 5 }
public interface ILoadable<TData>
{
}
public class Item : global::CoreSystemObject<global::ItemData>, global::ILoadable<global::ItemData>
{
    public Item() { }
}
public class ItemAsset : global::BaseAugmentationAsset
{
    public global::EquipmentType @equipment_type;
    public ItemAsset() { }
}
public abstract class ItemAssetLibrary<T> : global::BaseLibraryWithUnlockables<T> where T : global::ItemAsset
{
    public ItemAssetLibrary() { }
}
public class ItemData : global::BaseSystemData
{
    public ItemData() { }
}
public class ItemLibrary : global::ItemAssetLibrary<global::EquipmentAsset>
{
    public ItemLibrary() { }
}
public class ItemManager : global::CoreSystemManager<global::Item, global::ItemData>
{
    public ItemManager() { }
    public global::Item @generateItem(global::EquipmentAsset @pItemAsset, global::Kingdom @pKingdom = default, global::System.String @pWho = default, global::System.Int32 @pTries = 1, global::Actor @pActor = default, global::System.Int32 @pFakeCreationYear = 0, global::System.Boolean @pByPlayer = false) => throw null;
}
public class Kingdom : global::MetaObjectWithTraits<global::KingdomData, global::KingdomTrait>, global::ILoadable<global::KingdomData>
{
    public global::City @capital;
    public Kingdom() { }
    public global::System.Boolean @hasCapital() => throw null;
    public global::System.Boolean @hasKing() => throw null;
    public global::System.Boolean @isCiv() => throw null;
    public void @setKing(global::Actor @pActor, global::System.Boolean @pFromLoad = false) => throw null;
}
public class KingdomData : global::MetaObjectData
{
    public KingdomData() { }
}
public class KingdomTrait : global::BaseTrait<global::KingdomTrait>
{
    public KingdomTrait() { }
}
public class MapBox : global::UnityEngine.MonoBehaviour
{
    public global::CityManager @cities;
    public global::ItemManager @items;
    public global::ActorManager @units;
    public global::WarManager @wars;
    public MapBox() { }
}
public class MapStats
{
    public global::System.Boolean @is_world_ages_paused;
    public global::System.Single @world_ages_speed_multiplier;
    public MapStats() { }
}
public class MetaObjectData : global::BaseSystemData
{
    public MetaObjectData() { }
}
public class MetaObjectWithTraits<TData, TBaseTrait> : global::MetaObject<TData>, global::ILoadable<TData> where TData : global::MetaObjectData where TBaseTrait : global::BaseTrait<TBaseTrait>
{
    public MetaObjectWithTraits() { }
}
public abstract class MetaObject<TData> : global::CoreSystemObject<TData>, global::ILoadable<TData> where TData : global::MetaObjectData
{
    public MetaObject() { }
}
public abstract class MetaSystemManager<TObject, TData> : global::CoreSystemManager<TObject, TData> where TObject : global::MetaObject<TData>, new() where TData : global::MetaObjectData, new()
{
    public MetaSystemManager() { }
}
public class NanoObject
{
    public NanoObject() { }
    public virtual global::System.String @name { get => throw null; }
    public global::System.Boolean @isAlive() => throw null;
}
public class ResourceAsset : global::Asset
{
    public ResourceAsset() { }
}
public class ResourceLibrary : global::AssetLibrary<global::ResourceAsset>
{
    public ResourceLibrary() { }
}
public static class SelectedMetas
{
    public static global::City @selected_city;
}
public static class SelectedUnit
{
    public static global::Actor @unit { get => throw null; }
    public static global::System.Collections.Generic.List<global::Actor> @getAllSelectedList() => throw null;
    public static global::System.Boolean @isSet() => throw null;
    public static void @killSelected() => throw null;
}
public abstract class SimSystemManager<TObject, TData> : global::SystemManager<TObject, TData> where TObject : global::BaseSimObject, global::ILoadable<TData>, new() where TData : global::BaseObjectData, new()
{
    public SimSystemManager() { }
    public global::System.Collections.Generic.List<TObject> @getSimpleList() => throw null;
}
public abstract class SystemManager<TObject, TData> : global::BaseSystemManager where TObject : global::NanoObject, global::ILoadable<TData>, new() where TData : global::BaseSystemData, new()
{
    public SystemManager() { }
}
public class ThreadHelper : global::UnityEngine.MonoBehaviour
{
    public ThreadHelper() { }
    public static void @ExecuteInUpdate(global::System.Action @action) => throw null;
    public static global::System.Boolean @IsActive() => throw null;
}
public class War : global::MetaObject<global::WarData>, global::ILoadable<global::WarData>
{
    public War() { }
}
public class WarData : global::MetaObjectData
{
    public WarData() { }
}
public class WarManager : global::MetaSystemManager<global::War, global::WarData>
{
    public WarManager() { }
    public global::System.Collections.Generic.IEnumerable<global::War> @getActiveWars() => throw null;
    public void @stopAllWars() => throw null;
}
public static class World
{
    public static global::MapBox @world { get => throw null; }
}
public class WorldAgeAsset : global::Asset
{
    public WorldAgeAsset() { }
}
public class WorldAgeLibrary : global::AssetLibrary<global::WorldAgeAsset>
{
    public WorldAgeLibrary() { }
}
public class WorldAgeManager
{
    public WorldAgeManager() { }
    public global::System.Int32 @getCurrentSlotIndex() => throw null;
    public void @setAgeToSlot(global::WorldAgeAsset @pAsset, global::System.Int32 @pSlotIndex) => throw null;
    public void @startNextAge(global::System.Single @pStartProgress = 0f) => throw null;
}
public class WorldLog
{
    public WorldLog() { }
    public static void @logNewKing(global::Kingdom @pKingdom) => throw null;
}
public class WorldTimeScaleAsset : global::Asset
{
    public global::System.Single @multiplier;
    public WorldTimeScaleAsset() { }
}
public class WorldTip : global::UnityEngine.MonoBehaviour
{
    public WorldTip() { }
    public static void @showNow(global::System.String @pText, global::System.Boolean @pTranslate = true, global::System.String @pPosition = "center", global::System.Single @pTime = 3f, global::System.String @pColor = "#F3961F") => throw null;
}
