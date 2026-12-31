// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
namespace Blindflug.Ability
{
    public interface IAbility : global::Blind.MVRP.Model.IModel
    {
        public global::Blindflug.GameActions.IGameAction @Cooldown { get => throw null; }
    }
}
namespace Blindflug.Bots
{
    public interface IBotOverrides
    {
        public global::System.Boolean @Freeze { get => throw null; set { } }
    }
}
namespace Blindflug.Countries
{
    public interface ICountry : global::Blind.MVRP.Model.IModel
    {
        public global::System.Int32 @GraphId { get => throw null; }
        public global::System.Single @MaxHitPoints { get => throw null; }
        public global::System.Single @HitPoints { set { } }
        public global::Blindflug.GameActions.IGameAction @StunAction { get => throw null; }
    }
    public interface ICountryController
    {
        public void @BlockPermanently(global::System.Int32 @countryId) => throw null;
        public void @DealDamage(global::System.Int32 @id, global::System.Single @damage) => throw null;
        public global::Blindflug.Countries.ICountry @GetCountry(global::System.Int32 @id) => throw null;
        public global::Blindflug.Countries.ICountry @PrepareForNation(global::System.Int32 @countryId, global::System.Boolean @asCapital, global::System.Int32 @superpowerId) => throw null;
        public void @StunCountry(global::System.Int32 @countryId, global::System.Single @duration) => throw null;
    }
}
namespace Blindflug.Countries.DamageSystem
{
    public interface IDamageStrategy
    {
    }
    public class IceAgeDamageStrategy : global::Blindflug.Countries.DamageSystem.IDamageStrategy
    {
        public IceAgeDamageStrategy() { }
    }
    public class InstantDeathDamageStrategy : global::Blindflug.Countries.DamageSystem.IDamageStrategy
    {
        public InstantDeathDamageStrategy() { }
    }
    public class PointMeshCountDamageDealer
    {
        public PointMeshCountDamageDealer() { }
    }
    public class RegularDamageStrategy : global::Blindflug.Countries.DamageSystem.IDamageStrategy
    {
        public RegularDamageStrategy() { }
    }
}
namespace Blindflug.Diplomacy
{
    public interface IDiplomacyCheats
    {
        public void @ForgeTreaty(global::System.Collections.Generic.IList<global::Blindflug.Superpowers.ISuperpower> @powers) => throw null;
    }
    public interface IWorldDiplomacy : global::Blind.MVRP.Model.IModel
    {
    }
}
namespace Blindflug.Expanding
{
    public interface IExpansionController
    {
        public void @ConquerMultipleImmediate(global::System.Collections.Generic.IReadOnlyList<global::System.Int32> @countryIds, global::System.Int32 @superpowerId) => throw null;
    }
}
namespace Blindflug.FinalAtomicUnion
{
    public class FauCapitalDamageStrategy : global::Blindflug.Countries.DamageSystem.IDamageStrategy
    {
        public FauCapitalDamageStrategy() { }
    }
}
namespace Blindflug.Game.Session
{
    public static class GameSessionDescriptionExtensions
    {
        public static global::System.Boolean @IsMultiplayer(this global::Blindflug.Game.Session.IGameSessionDescription @description) => throw null;
    }
    public static class GameSessionExtensions
    {
        public static global::Blindflug.Players.IPlayer @GetLocalPlayer(this global::Blindflug.Game.Session.IGameSession @session) => throw null;
    }
    public interface IGameSession : global::Blind.MVRP.Model.IModel
    {
        public global::System.Collections.Generic.IList<global::Blindflug.Players.IPlayer> @Players { get => throw null; }
        public global::System.Boolean @IsScanning { get => throw null; set { } }
        public global::Blindflug.Game.Session.IGameSessionDescription @Description { get => throw null; }
    }
    public interface IGameSessionDescription
    {
    }
}
namespace Blindflug.GameActions
{
    public enum GameActionState : int { @Started = 0, @Completed = 1, @Cancelled = 2, @Paused = 3 }
    public enum GameActionType : int { @None = 1, @Attack = 2, @Defend = 4, @Expand = 8, @Construct = 16, @Deconstruct = 32, @Cooldown = 64, @Research = 128, @Negotiate = 256, @Stun = 512, @Return = 1024, @Composite = 2048, @Spawn = 4096 }
    public interface IGameAction : global::Blind.MVRP.Model.IModel
    {
        public global::System.Int32 @Owner { get => throw null; }
        public global::Blindflug.GameActions.GameActionType @Type { get => throw null; }
        public global::System.Single @Progress { set { } }
        public global::System.Boolean @IsActive { get => throw null; }
        public global::Blindflug.GameActions.GameActionState @State { get => throw null; }
        public global::System.Collections.Generic.IList<global::Blindflug.GameActions.IGameAction> @InnerActions { get => throw null; }
        public global::System.Boolean @IsParent { get => throw null; }
    }
}
namespace Blindflug.Hotkeys
{
    public class MultiselectReporter
    {
        public MultiselectReporter() { }
    }
}
namespace Blindflug.InputUtilities
{
    public static class KeyboardKeys
    {
        public static global::System.Boolean @IsPressed(global::UnityEngine.KeyCode @keyCode) => throw null;
    }
}
namespace Blindflug.Nations
{
    public interface INation : global::Blind.MVRP.Model.IModel
    {
        public global::Blindflug.Countries.ICountry @Country { get => throw null; }
        public global::Blindflug.Nations.NationSilos @Silos { get => throw null; }
        public global::Blindflug.GameActions.IGameAction @Activity { get => throw null; }
        public global::System.Int32 @GraphId { get => throw null; }
        public global::System.Int32 @SiloCapacity { get => throw null; }
    }
    public class NationSilos
    {
        public NationSilos() { }
        public global::Blindflug.Rockets.Silo[] @SiloArray { get => throw null; }
        public global::System.Int32 @Count { get => throw null; }
    }
}
namespace Blindflug.Players
{
    public interface IPlayer : global::Blind.MVRP.Model.IModel
    {
        public global::Blindflug.Superpowers.ISuperpower @Superpower { get => throw null; }
    }
}
namespace Blindflug.Research
{
    public interface IResearchController
    {
        public void @FinishResearch(global::System.Int32 @superpowerId, global::System.String @researchName) => throw null;
    }
    public interface ISuperpowerResearch : global::Blind.MVRP.Model.IModel
    {
        public global::System.Int32 @SuperpowerId { get => throw null; }
        public global::Blindflug.Research.Data.IResearchLibrary @Subjects { get => throw null; }
    }
}
namespace Blindflug.Research.Data
{
    public interface IResearchLibrary
    {
        public global::System.Collections.Generic.IReadOnlyList<global::Blindflug.Research.Data.ResearchTreeNode> @Nodes { get => throw null; }
    }
    public class ResearchTreeNode
    {
        public ResearchTreeNode() { }
        public global::System.String @Id { get => throw null; }
        public global::UniRx.ReactiveProperty<global::System.Boolean> @IsResearched { get => throw null; }
    }
}
namespace Blindflug.Research.Effects
{
    public class EffectsBlackboard
    {
        public EffectsBlackboard() { }
        public T @Get<T>(global::System.String @key) => throw null;
        public void @Set<T>(global::System.String @key, T @value) => throw null;
    }
}
namespace Blindflug.Rockets
{
    public class Silo
    {
        public Silo() { }
        public global::System.Int32 @ReadyCount { get => throw null; set { } }
    }
}
namespace Blindflug.Rockets.Offenders
{
    public class DamageDictionary
    {
        public DamageDictionary() { }
    }
    public interface IOffender : global::Blind.MVRP.Model.IModel
    {
        public global::System.Single @HitPoints { get => throw null; set { } }
        public global::System.Int32 @OwnerId { get => throw null; }
        public global::Blindflug.Rockets.Offenders.DamageDictionary @DamageDistribution { get => throw null; }
    }
}
namespace Blindflug.Superpowers
{
    public interface ISuperpower : global::Blind.MVRP.Model.IModel
    {
        public global::System.Int32 @SuperpowerId { get => throw null; }
        public global::System.Collections.Generic.IList<global::Blindflug.Nations.INation> @Nations { get => throw null; }
        public global::System.Boolean @IsAlive { get => throw null; set { } }
        public global::System.Int32 @SiloCapacity { get => throw null; }
        public global::Blindflug.Research.Effects.EffectsBlackboard @Effects { get => throw null; }
        public global::Blindflug.Superpowers.Abilities.ISuperpowerAbilities @Abilities { get => throw null; }
    }
}
namespace Blindflug.Superpowers.Abilities
{
    public interface ISuperpowerAbilities : global::Blind.MVRP.Model.IModel
    {
        public global::Blindflug.Ability.IAbility @Scan { get => throw null; }
        public global::Blindflug.Ability.IAbility @Superweapon1 { get => throw null; }
        public global::Blindflug.Ability.IAbility @Superweapon2 { get => throw null; }
        public global::Blindflug.Ability.IAbility @DefenseBuildup { get => throw null; }
    }
}
namespace Blindflug.Superweapons
{
    public class CobaltBombController : global::Blindflug.Superweapons.SuperweaponController
    {
        public CobaltBombController() { }
    }
    public class DirtyBombController : global::Blindflug.Superweapons.SuperweaponController
    {
        public DirtyBombController() { }
    }
    public abstract class SuperweaponController
    {
        public SuperweaponController() { }
    }
}
