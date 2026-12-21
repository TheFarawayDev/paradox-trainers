// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public class CameraSelector : global::UnityEngine.MonoBehaviour
{
    public global::Character.PlayerController @character;
    public CameraSelector() { }
    public static global::CameraSelector @shared { get => throw null; }
}
public struct EntityReference
{
}
public class TrainController : global::UnityEngine.MonoBehaviour
{
    public TrainController() { }
    public static global::TrainController @Shared { get => throw null; }
    public global::Model.Car @SelectedCar { get => throw null; }
    public global::System.Collections.Generic.IReadOnlyCollection<global::Model.Car> @Cars { get => throw null; }
}
namespace Character
{
    public class CharacterController : global::UnityEngine.MonoBehaviour
    {
        public global::System.Single @jumpUpSpeed;
        public global::System.Single @maxStableMoveSpeed;
        public global::System.Single @runMoveSpeed;
        public CharacterController() { }
    }
    public class PlayerController : global::UnityEngine.MonoBehaviour
    {
        public global::Character.CharacterController @character;
        public PlayerController() { }
    }
}
namespace Game
{
    public class GameBehaviour : global::UnityEngine.MonoBehaviour
    {
        public GameBehaviour() { }
    }
}
namespace Game.Messages
{
    public interface IGameMessage
    {
    }
    public interface IPropertyValue
    {
    }
    public struct IntPropertyValue : global::Game.Messages.IPropertyValue
    {
        public IntPropertyValue(global::System.Int32 @value) => throw null;
    }
    public struct PropertyChange : global::Game.Messages.IGameMessage
    {
        public PropertyChange(global::System.String @objectId, global::System.String @key, global::Game.Messages.IPropertyValue @value) => throw null;
        public enum Control : int { @Throttle = 0, @Reverser = 1, @LocomotiveBrake = 2, @TrainBrake = 3, @Horn = 4, @Bell = 5, @Handbrake = 6, @Bleed = 7, @Compressor = 8, @CutOut = 9, @Idle = 10, @Headlight = 11, @BrakeStyle = 12, @Condition = 13, @Derailment = 14, @Mu = 15, @CylinderCock = 16, @Hotbox = 17 }
    }
    public struct WaitTime : global::Game.Messages.IGameMessage
    {
        public global::System.Single @Hours;
    }
}
namespace Game.Progression
{
    public class Progression : global::UnityEngine.MonoBehaviour
    {
        public Progression() { }
        public static global::Game.Progression.Progression @Shared { get => throw null; }
        public void @Advance() => throw null;
    }
}
namespace Game.Reputation
{
    public class ReputationTracker : global::Game.GameBehaviour
    {
        public ReputationTracker() { }
        public static global::Game.Reputation.ReputationTracker @Shared { get => throw null; }
        public global::System.Single @Reputation { get => throw null; }
    }
}
namespace Game.State
{
    public class GameStorage
    {
        public GameStorage() { }
        public global::System.Single @TimeMultiplier { get => throw null; set { } }
        public global::System.Int32 @LoanAmount { get => throw null; set { } }
        public global::System.Single @UnbilledAutoEngineerRunDuration { get => throw null; set { } }
    }
    public class Ledger
    {
        public Ledger() { }
        public enum Category : int { @Bank = 0, @Freight = 1, @Passenger = 2, @Fuel = 3, @Loan = 4, @Equipment = 5, @WagesRepair = 6, @Progression = 7, @WagesAI = 8, @RepairSupplies = 9 }
    }
    public class StateManager : global::UnityEngine.MonoBehaviour
    {
        public StateManager() { }
        public static global::Game.State.StateManager @Shared { get => throw null; }
        public global::Game.State.GameStorage @Storage { get => throw null; }
        public static void @ApplyLocal(global::Game.Messages.IGameMessage @gameMessage) => throw null;
        public void @ApplyToBalance(global::System.Int32 @amount, global::Game.State.Ledger.Category @category, global::EntityReference? @payee, global::System.String @memo = default, global::System.Int32 @count = 0, global::System.Boolean @quiet = false) => throw null;
        public global::System.Int32 @GetBalance() => throw null;
    }
}
namespace Model
{
    public class Car : global::UnityEngine.MonoBehaviour
    {
        public static global::System.Single @BrakeForceMultiplier;
        public static global::System.Single @OilUseMultiplier;
        public static global::System.Single @WearMultiplier;
        public Car() { }
        public global::Model.Definition.Data.CarDefinition @Definition { get => throw null; }
        public global::System.Single @VelocityMphAbs { get => throw null; }
        public global::Model.Physics.IntegrationSet @set { get => throw null; }
        public static global::System.Single @TractiveForceMultiplier { get => throw null; set { } }
        public global::System.Single @Orientation { get => throw null; }
        public global::Model.CarControlProperties @ControlProperties { get => throw null; }
        public global::Model.Definition.CarArchetype @Archetype { get => throw null; }
        public global::System.Single @Condition { get => throw null; }
        public global::System.Boolean @HasHotbox { get => throw null; }
        public global::System.Boolean @IsDerailed { get => throw null; }
        public global::System.Boolean @NeedsOiling { get => throw null; }
        public void @ApplyDerailmentDelta(global::System.Single @delta, global::System.String @reasonFormat = "", params global::System.Object[] @formatParams) => throw null;
        public global::System.Collections.Generic.IEnumerable<global::Model.Car> @EnumerateCoupled(global::Model.Car.LogicalEnd @fromEnd = (global::Model.Car.LogicalEnd)(0)) => throw null;
        public void @OffsetOiled(global::System.Single @oil) => throw null;
        public void @ResetAtRest() => throw null;
        public void @SetCondition(global::System.Single @condition) => throw null;
        public enum LogicalEnd : int { @A = 0, @B = 1 }
    }
    public class CarControlProperties
    {
        public CarControlProperties() { }
        public global::KeyValue.Runtime.Value this[global::Game.Messages.PropertyChange.Control @control] { set { } }
    }
}
namespace Model.Ops
{
    public static class CarExtensions
    {
        public static global::Model.Ops.CarLoadInfo? @GetLoadInfo(this global::Model.Car @car, global::System.Int32 @slot) => throw null;
        public static void @SetLoadInfo(this global::Model.Car @car, global::System.Int32 @slot, global::Model.Ops.CarLoadInfo? @info) => throw null;
    }
    public struct CarLoadInfo
    {
        public global::System.Single @Quantity;
        public CarLoadInfo(global::System.String @loadId, global::System.Single @quantity) => throw null;
    }
    public struct Contract
    {
        public global::System.Int32 @Tier;
        public Contract(global::System.Int32 @tier) => throw null;
    }
    public class Industry : global::Game.GameBehaviour
    {
        public global::System.Boolean @usesContract;
        public Industry() { }
        public global::System.Boolean @ProgressionDisabled { get => throw null; }
        public global::Model.Ops.Contract? @Contract { get => throw null; }
        public void @SetContract(global::Model.Ops.Contract? @contract) => throw null;
    }
    public class OpsController : global::UnityEngine.MonoBehaviour
    {
        public OpsController() { }
        public static global::Model.Ops.OpsController @Shared { get => throw null; }
        public global::Model.Ops.Industry[] @AllIndustries { get => throw null; }
    }
}
namespace Model.Physics
{
    public class IntegrationSet
    {
        public IntegrationSet() { }
        public void @SetVelocity(global::System.Single @velocity, global::System.Collections.Generic.IReadOnlyList<global::Model.Car> @cars) => throw null;
    }
}
namespace Network
{
    public enum ConnectionMode : int { @Singleplayer = 0, @MultiplayerClient = 1, @MultiplayerServer = 2 }
    public static class Multiplayer
    {
        public static global::System.Boolean @IsClientActive { get => throw null; }
        public static global::Network.ConnectionMode @Mode { get => throw null; }
        public static global::System.Boolean @IsHost { get => throw null; }
    }
}
