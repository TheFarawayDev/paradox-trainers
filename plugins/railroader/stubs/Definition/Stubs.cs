// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
namespace Model.Definition
{
    public enum CarArchetype : int { @Uncategorized = 0, @LocomotiveDiesel = 1, @LocomotiveSteam = 2, @Boxcar = 3, @Flat = 4, @Tank = 5, @HopperOpen = 6, @Caboose = 7, @Tender = 8, @Gondola = 9, @Coach = 10, @Baggage = 11 }
}
namespace Model.Definition.Data
{
    public class CarDefinition : global::Model.Definition.Data.ObjectDefinition
    {
        public CarDefinition() { }
        public global::System.Collections.Generic.List<global::Model.Definition.Data.LoadSlot> @LoadSlots { get => throw null; }
    }
    public class LoadSlot
    {
        public LoadSlot() { }
        public global::System.Single @MaximumCapacity { get => throw null; }
        public global::System.String @RequiredLoadIdentifier { get => throw null; }
    }
    public abstract class ObjectDefinition
    {
        public ObjectDefinition() { }
    }
}
