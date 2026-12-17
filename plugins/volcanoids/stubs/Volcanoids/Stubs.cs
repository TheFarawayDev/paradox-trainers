// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public class AmmoDefinition : global::ItemDefinition
{
    public AmmoDefinition() { }
}
public class Armor : global::HealthFilter
{
    public Armor() { }
    public global::ArmorDefinition @Definition { get => throw null; }
    public global::System.Single @HP { get => throw null; }
    public global::System.Single @Level { get => throw null; }
    public void @SetArmor(global::ArmorDefinition @armor, global::System.Single @level) => throw null;
}
public class ArmorDefinition : global::Definition
{
    public global::System.Single @MaxHP;
    public ArmorDefinition() { }
}
public class CharacterActuator : global::UnityEngine.MonoBehaviour
{
    public CharacterActuator() { }
    public struct Constants
    {
        public global::System.Single @GravityMultiplier;
        public global::System.Single @JumpSpeed;
    }
}
public class ClaimDrillshipSpawner : global::UnityEngine.MonoBehaviour
{
    public ClaimDrillshipSpawner() { }
    public global::Train[] @Prefabs { get => throw null; }
}
public class CogHealth : global::Health
{
    public CogHealth() { }
}
public class CogHunt : global::UnityEngine.Networking.NetworkBehaviour
{
    public CogHunt() { }
    public static global::CogHunt @Instance { get => throw null; }
    public static global::System.Boolean @IsActive { get => throw null; }
    public void @Expire() => throw null;
    public void @SetStartTime(global::System.Single @startTime) => throw null;
}
public abstract class CogMission : global::TrackingBehaviour<global::CogMission>
{
    public CogMission() { }
}
public class CogThreatLevel : global::UnityEngine.Networking.NetworkBehaviour
{
    public CogThreatLevel() { }
    public static global::CogThreatLevel @Instance { get => throw null; }
    public global::System.Single @Level { get => throw null; set { } }
}
public class CogWorkMission : global::CogMission
{
    public CogWorkMission() { }
    public global::System.Single @RemainingTime { get => throw null; }
}
public class CommonStats : global::RuntimeAssetCache<global::CommonStats>
{
    public global::ItemStat @LoadedAmmo;
    public global::ItemStat @LoadedAmmoAmount;
    public CommonStats() { }
}
public enum DamageType : int { @Unknown = 0, @Melee = 1, @Projectile = 2, @Explosive = 3, @Physical = 4, @Healing = 5, @Electricity = 6, @Lava = 16, @Eruption = 17, @Water = 18, @Heat = 19, @Shutdown = 20, @Status = 21 }
public class DestroyedModule : global::UnityEngine.Networking.NetworkBehaviour
{
    public DestroyedModule() { }
}
public class DevSettings
{
    public global::System.Single @AIEffectiveRangeMultiplier;
    public global::System.Single @AIMaxRangeMultiplier;
    public global::System.Boolean @DisableAI;
    public global::System.Boolean @DisableAgentSpawner;
    public global::System.Boolean @DisableBlastDeath;
    public global::System.Boolean @DisableCrewChecks;
    public global::System.Boolean @DisableDrillshipSpawner;
    public global::System.Boolean @DisableTurrets;
    public global::System.Boolean @FullHelp;
    public global::System.Single @HackSpeed;
    public global::System.Boolean @InfiniteAmmo;
    public global::System.Boolean @InfiniteBuilding;
    public global::System.Boolean @InfiniteHealth;
    public global::System.Int32 @InventorySizeMultiplier;
    public global::System.Single @IslandTimeMultiplier;
    public global::System.Single @ProductionMultiplier;
    public global::System.Single @SurfaceSpeed;
    public global::System.Single @ToolMovementSpring;
    public global::System.Single @ToolRotationSpring;
    public global::System.Single @UndergroundSpeed;
    public global::System.Boolean @UnlockQuests;
    public DevSettings() { }
    public static global::DevSettings @Instance { get => throw null; }
}
public abstract class Drillship : global::UnityEngine.MonoBehaviour
{
    public Drillship() { }
}
public class DrillshipMissionInfo : global::UnityEngine.MonoBehaviour
{
    public DrillshipMissionInfo() { }
    public global::System.Single @RemainingTime { get => throw null; }
    public void @Expire() => throw null;
}
public class DrillshipTemperature : global::UnityEngine.MonoBehaviour
{
    public DrillshipTemperature() { }
    public global::System.Single @Temperature { get => throw null; }
    public global::System.Single @Redline { get => throw null; }
}
public class DropCrate : global::UnityEngine.Networking.NetworkBehaviour
{
    public DropCrate() { }
}
public class FactoryStation : global::Producer
{
    public FactoryStation() { }
    public global::Recipe @LoadedInputs { get => throw null; }
}
public static class GameProgression
{
    public static void @SetProgression(global::System.Int32 @progression) => throw null;
}
public class GameSettings : global::SettingsBase<global::GameSettings>
{
    public global::System.Single @AttackGroupSize;
    public global::System.Single @DefenseGroupSize;
    public global::System.Single @DepositRichness;
    public global::System.Single @DrillshipDifficulty;
    public global::System.Single @EnemyIncomingDamage;
    public global::System.Single @EnemyRespawnRate;
    public global::System.Single @EruptionFrequency;
    public global::System.Single @GroupSizePerExtraPlayer;
    public global::System.Single @PlayerIncomingDamage;
    public global::System.Single @RespawnRatePerExtraPlayer;
    public global::System.Single @WorkGroupSize;
    public GameSettings() { }
    public static global::GameSettings @Current { get => throw null; }
}
public class Health : global::UnityEngine.MonoBehaviour
{
    public Health() { }
    public global::System.Int32 @MaxHP { get => throw null; set { } }
    public global::System.Single @CurrentHP { get => throw null; set { } }
    public global::System.Single @Level { get => throw null; set { } }
    public global::System.Boolean @IsDead { get => throw null; }
    public void @SetHealthLevel(global::System.Single @newHealthLevel, global::UnityEngine.GameObject @source, global::DamageType @type) => throw null;
}
public abstract class HealthFilter : global::UnityEngine.Networking.NetworkBehaviour
{
    public HealthFilter() { }
}
public class HelperDroneManufacturing : global::UnityEngine.Networking.NetworkBehaviour
{
    public HelperDroneManufacturing() { }
    public global::System.Boolean @IsManufacturing { get => throw null; }
    public global::System.Single @Progress { get => throw null; }
    public void @SetProgress(global::System.Single? @progress) => throw null;
}
public class HudNotification : global::Definition
{
    public HudNotification() { }
    public enum DisplayCategory : int { @Normal = 0, @Critical = 1 }
}
public static class HudNotifications
{
}
public interface INetworkPlayerInput<T> : global::UnityEngine.Networking.INetworkSerializable where T : struct
{
}
public interface ITrainTarget
{
}
public class Inventory : global::InventorySlotsBase
{
    public Inventory() { }
    public global::System.Int32 @SlotCount { get => throw null; }
    public global::System.Int32 @Add(global::ItemDefinition @item, global::PropertySetReader @stats, global::System.Int32 @amount, global::System.Int32 @hintSlotIndex = 0) => throw null;
    public global::InventoryItem @GetSlot(global::System.Int32 @index) => throw null;
    public void @SetSlot(global::System.Int32 @slotIndex, global::InventoryItem @slot) => throw null;
}
public abstract class InventoryAggregate : global::InventoryBase
{
    public InventoryAggregate() { }
}
public abstract class InventoryBase : global::UnityEngine.MonoBehaviour
{
    public InventoryBase() { }
    public virtual global::System.Int32 @Add(global::UnityEngine.GameObject @context, global::ItemDefinition @item, global::PropertySetReader @stats, global::System.Int32 @amount, global::System.Int32 @hintSlotIndex) => throw null;
    public virtual global::System.Int32 @GetAmount(global::ItemDefinition @item, global::System.Int32 @maxRequiredAmount) => throw null;
    public virtual global::System.Int32 @Remove(global::UnityEngine.GameObject @context, global::ItemDefinition @item, global::System.Int32 @amountToRemove, global::System.Int32 @hintSlotIndex) => throw null;
}
public struct InventoryItem
{
    public global::System.Int32 @Amount;
    public global::ItemDefinition @Item;
    public global::PropertySetReader @Stats;
}
public abstract class InventorySlotsBase : global::InventoryBase
{
    public InventorySlotsBase() { }
}
public class Island : global::UnityEngine.Networking.NetworkBehaviour
{
    public Island() { }
    public static global::Island @Current { get => throw null; }
    public global::IslandState @EruptionState { get => throw null; }
    public global::IslandState @BeforeEruptionState { get => throw null; }
    public global::IslandState @State { get => throw null; }
    public global::IslandState @NextState { get => throw null; }
    public global::System.Int32 @NextStateIndex { get => throw null; }
    public global::System.Single @StateRemainingTime { get => throw null; }
    public global::System.Collections.Generic.ArrayReader<global::IslandState> @States { get => throw null; }
    public void @SetState(global::System.Int32 @newState) => throw null;
}
public abstract class IslandBehaviour : global::UnityEngine.MonoBehaviour
{
    public IslandBehaviour() { }
}
public class IslandDepositRegeneration : global::IslandBehaviour
{
    public IslandDepositRegeneration() { }
    public static void @RegenerateCycle() => throw null;
}
public class IslandState : global::Definition
{
    public IslandState() { }
    public global::System.Single @LengthSeconds { get => throw null; }
}
public class ItemDefinition : global::Definition
{
    public global::System.Int32 @MaxStack;
    public ItemDefinition() { }
    public global::System.String @Name { get => throw null; }
}
public class ItemMemory : global::TrackingBehaviour<global::ItemMemory>
{
    public ItemMemory() { }
    public void @AddKnownItem(global::ItemDefinition @item) => throw null;
}
public class ItemStat : global::Property
{
    public ItemStat() { }
}
public class LandingSite : global::TrackingBehaviour<global::LandingSite>, global::ITrainTarget
{
    public LandingSite() { }
    public global::System.String @Name { get => throw null; }
    public global::Train @Train { get => throw null; }
    public static global::LandingSite @FindNext(global::LandingSite @current, global::System.Int32 @offset) => throw null;
}
public class MapMemory : global::UnityEngine.Networking.NetworkBehaviour
{
    public MapMemory() { }
    public void @ClearAll() => throw null;
    public void @RevealAll() => throw null;
}
public class MiningDrone : global::UnityEngine.Networking.NetworkBehaviour
{
    public MiningDrone() { }
}
public abstract class NetworkInterpolationBase : global::UnityEngine.MonoBehaviour
{
    public NetworkInterpolationBase() { }
}
public abstract class NetworkPlayerTransform<TInput, TState> : global::NetworkInterpolationBase where TInput : struct where TState : struct
{
    public NetworkPlayerTransform() { }
}
public abstract class NetworkStateComponent : global::UnityEngine.Networking.NetworkBehaviour
{
    public NetworkStateComponent() { }
}
public class OnlineCargo : global::InventoryAggregate
{
    public OnlineCargo() { }
}
public class PlayerHealth : global::Health
{
    public PlayerHealth() { }
}
public struct PlayerInputData : global::INetworkPlayerInput<global::PlayerInputData>, global::UnityEngine.Networking.INetworkSerializable
{
}
public class PlayerMovement : global::NetworkPlayerTransform<global::PlayerInputData, global::PlayerMovementState>
{
    public PlayerMovement() { }
}
public struct PlayerMovementState : global::UnityEngine.Networking.INetworkSerializable
{
}
public class PlayerRespawn : global::UnityEngine.Networking.NetworkBehaviour
{
    public PlayerRespawn() { }
    public global::System.Boolean @CanRevive { get => throw null; }
    public void @Revive(global::System.Single @healthLevel, global::UnityEngine.Networking.NetworkIdentity @reviver) => throw null;
}
public class PlayerSafeGuard : global::UnityEngine.MonoBehaviour
{
    public PlayerSafeGuard() { }
    public static void @ResetPlayer(global::UnityEngine.GameObject @player) => throw null;
}
public class PlayerSaving : global::UnityEngine.MonoBehaviour
{
    public PlayerSaving() { }
    public global::System.Double @LastAutoSaveTime { set { } }
    public global::System.Boolean @CanSave { get => throw null; }
    public void @QuickSave() => throw null;
}
public class PowerPlant : global::UnityEngine.Networking.NetworkBehaviour
{
    public global::System.Single @EnergyPerSecond;
    public global::System.Single @StoredFuelEnergy;
    public PowerPlant() { }
}
public abstract class PreciseColliderBase : global::UnityEngine.MonoBehaviour
{
    public PreciseColliderBase() { }
}
public abstract class Producer : global::UnityEngine.Networking.NetworkBehaviour
{
    public Producer() { }
    public global::Recipe @ActiveRecipe { get => throw null; }
    public global::System.Int32 @QueueSize { get => throw null; }
    public global::System.Single @Progress { get => throw null; }
    public virtual global::System.Int32 @LoadedInputAmount { get => throw null; }
    public virtual global::InventoryBase @GetPullInventory() => throw null;
}
public class Ragdoll : global::PreciseColliderBase
{
    public Ragdoll() { }
}
public class Recipe : global::Definition
{
    public global::InventoryItem[] @Inputs;
    public global::InventoryItem @Output;
    public Recipe() { }
}
public class RecipeUnlockGroup : global::Definition
{
    public global::ItemDefinition[] @Items;
    public RecipeUnlockGroup() { }
}
public abstract class SettingsBase
{
    public SettingsBase() { }
}
public abstract class SettingsBase<T> : global::SettingsBase where T : class, new()
{
    public SettingsBase() { }
    public static void @RaiseChanged() => throw null;
}
public class Stamina : global::UnityEngine.MonoBehaviour
{
    public Stamina() { }
    public global::System.Single @MaxStamina { get => throw null; set { } }
    public global::System.Single @Level { set { } }
    public global::System.Single @Recharge { get => throw null; set { } }
}
public class SurfaceMapReveal : global::UnityEngine.MonoBehaviour
{
    public SurfaceMapReveal() { }
    public global::MapMemory @Memory { get => throw null; }
}
public class Target : global::UnityEngine.Networking.NetworkBehaviour
{
    public Target() { }
}
public abstract class Tool : global::UnityEngine.Networking.NetworkBehaviour
{
    public Tool() { }
}
public class ToolItemDefinition : global::ItemDefinition
{
    public global::Tool @Prefab;
    public ToolItemDefinition() { }
}
public abstract class ToolUser : global::UnityEngine.Networking.NetworkBehaviour
{
    public ToolUser() { }
    public virtual global::Tool @ActiveTool { get => throw null; }
}
public class Tools : global::ToolUser
{
    public Tools() { }
}
public class Train : global::UnityEngine.Networking.NetworkBehaviour
{
    public Train() { }
    public global::LandingSite @Location { get => throw null; }
    public global::LandingSite @ClosestLandingSite { get => throw null; }
    public global::ITrainTarget @Target { get => throw null; }
    public global::System.Boolean @IsOnSurface { get => throw null; }
    public void @Teleport(global::LandingSite @landingSite, global::TrainState @state, global::System.Boolean @hasFinished) => throw null;
}
public class TrainCoreItemDefinition : global::ItemDefinition
{
    public global::System.Int32 @MaxEnergy;
    public global::System.Int32 @SlotCount;
    public TrainCoreItemDefinition() { }
}
public class TrainCrew : global::UnityEngine.Networking.NetworkBehaviour
{
    public TrainCrew() { }
    public global::System.Boolean @IsAiOwned { get => throw null; }
    public global::System.Boolean @CanUse(global::UnityEngine.GameObject @user) => throw null;
}
public static class TrainCrewExtensions
{
    public static void @Claim(this global::TrainCrew @trainCrew, global::UnityEngine.GameObject @player) => throw null;
}
public class TrainCrewMember : global::UnityEngine.Networking.NetworkBehaviour
{
    public TrainCrewMember() { }
    public global::TrainCrew @PrimaryDrillship { get => throw null; }
}
public class TrainDrillItemDefinition : global::ItemDefinition
{
    public TrainDrillItemDefinition() { }
}
public class TrainEngineItemDefinition : global::ItemDefinition
{
    public TrainEngineItemDefinition() { }
}
public class TrainHullItemDefinition : global::ItemDefinition
{
    public TrainHullItemDefinition() { }
}
public class TrainRuntime : global::NetworkStateComponent
{
    public TrainRuntime() { }
    public global::System.Single @Energy { get => throw null; }
    public global::System.Single @MaxEnergy { get => throw null; }
    public global::System.Collections.Generic.HashSetReader<global::PowerPlant> @EnergyProducers { get => throw null; }
    public global::System.Collections.Generic.HashSetReader<global::Health> @HealthObjects { get => throw null; }
}
public enum TrainState : int { @Deploy = 1, @Pack = 2, @Surface = 4, @Underground = 8, @Travel = 16 }
public class TrainTracksItemDefinition : global::ItemDefinition
{
    public TrainTracksItemDefinition() { }
}
public class TrainUpgrades : global::InventoryBase
{
    public TrainUpgrades() { }
    public global::TrainCoreItemDefinition @Core { get => throw null; set { } }
    public global::TrainEngineItemDefinition @Engine { get => throw null; set { } }
    public global::TrainDrillItemDefinition @Drill { get => throw null; set { } }
    public global::TrainTracksItemDefinition @Tracks { get => throw null; set { } }
    public global::TrainHullItemDefinition @Hull { get => throw null; set { } }
    public global::System.Single @Radar { get => throw null; set { } }
    public global::System.Boolean @IsInstalled(global::ItemDefinition @upgradeItem) => throw null;
}
public static class TrainWagonExtensions
{
    public static global::System.Boolean @HasPlayerInside(this global::TrainWagons @wagons) => throw null;
}
public class TrainWagons : global::Drillship
{
    public TrainWagons() { }
    public global::Train @Train { get => throw null; }
    public global::TrainCrew @Crew { get => throw null; }
    public global::System.Int32 @WagonCount { get => throw null; }
    public global::WagonData @AddWagon() => throw null;
}
public struct WagonData
{
}
public class Weapon : global::Tool
{
    public Weapon() { }
    public global::WeaponReloader @Reloader { get => throw null; }
}
public abstract class WeaponHitHandler : global::UnityEngine.Networking.NetworkBehaviour
{
    public WeaponHitHandler() { }
}
public class WeaponMining : global::WeaponHitHandler
{
    public WeaponMining() { }
    public global::System.Single @MiningAmount { get => throw null; set { } }
    public global::System.Single @MiningEfficiency { get => throw null; set { } }
}
public abstract class WeaponModification : global::UnityEngine.MonoBehaviour
{
    public WeaponModification() { }
}
public abstract class WeaponReloader : global::UnityEngine.Networking.NetworkBehaviour
{
    public WeaponReloader() { }
    public virtual global::System.Int32 @AmmoCapacity { get => throw null; }
    public virtual global::System.Int32 @LoadedAmmoAmount { get => throw null; }
    public virtual global::ItemDefinition @LoadedAmmoItem { get => throw null; }
    public global::System.Single @ReloadCooldown { get => throw null; }
    public global::System.Boolean @IsReloading { get => throw null; }
    public virtual void @SetLoadedAmmo(global::ItemDefinition @ammo, global::System.Int32 @amount) => throw null;
}
public class WeaponReloaderAmmo : global::WeaponReloaderDefault
{
    public WeaponReloaderAmmo() { }
    public global::WeaponReloaderAmmoDefinition @Definition { get => throw null; }
}
public class WeaponReloaderAmmoDefinition : global::Definition
{
    public global::System.Int32 @AmmoCapacity;
    public global::AmmoDefinition[] @Ammunition;
    public WeaponReloaderAmmoDefinition() { }
}
public abstract class WeaponReloaderDefault : global::WeaponReloader
{
    public WeaponReloaderDefault() { }
}
public class WeaponStatsModification : global::WeaponModification
{
    public global::System.Single @AimConeMultiplier;
    public global::System.Single @DamageMultiplier;
    public global::System.Single @EffectiveRangeMultiplier;
    public global::System.Single @HipConeMultiplier;
    public global::System.Single @MuzzleVelocityMultiplier;
    public global::System.Single @ProjectileCountMultiplier;
    public global::System.Single @RangeMultiplier;
    public global::System.Single @RateOfFireMultiplier;
    public global::System.Single @RecoilFirstShotMultiplier;
    public global::System.Single @RecoilHorizontalMultipler;
    public global::System.Single @RecoilVerticalMultiplier;
    public global::System.Single @SpreadMultiplier;
    public WeaponStatsModification() { }
}
public class Worktable : global::Producer
{
    public Worktable() { }
    public global::Recipe @LoadedInputs { get => throw null; }
    public global::System.Boolean @TryGetUserInventory(out global::Inventory @inventory) => throw null;
}
