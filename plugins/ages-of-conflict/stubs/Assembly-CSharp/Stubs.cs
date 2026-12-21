// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public class AISettings
{
    public global::System.Boolean @alwaysAnnex;
    public global::System.Boolean @createAlliances;
    public global::System.Boolean @joinAlliances;
    public global::System.Boolean @puppetRevolts;
    public global::System.Boolean @revolts;
    public global::System.Boolean @startWars;
    public AISettings() { }
}
public class BaseStateMachine : global::UnityEngine.MonoBehaviour
{
    public BaseStateMachine() { }
}
public class City
{
    public City() { }
    public global::System.Single @RevoltProgress { set { } }
    public void @SetRightfulOwner(global::Nation @n) => throw null;
}
public class Events : global::MySingleton<global::Events>
{
    public static global::System.Collections.Generic.List<global::Nation> @activeNations;
    public static global::System.Collections.Generic.List<global::War> @activeWars;
    public Events() { }
    public static global::Nation @GetN(global::System.Int32 @id) => throw null;
    public global::System.Boolean @ManualAlly(global::Nation @a, global::Nation @b) => throw null;
    public void @ManualAnnex(global::Nation @a, global::Nation @b, global::System.Boolean @overrideRightfulCityOwner) => throw null;
    public global::System.Boolean @ManualPuppet(global::Nation @liege, global::Nation @puppet) => throw null;
}
public class LandTile
{
    public LandTile() { }
    public global::Nation @owner { get => throw null; }
    public void @SeizeTile(global::Nation @nation) => throw null;
    public void @SetRightfulOwner(global::Nation @nation) => throw null;
    public global::System.Boolean @isTheCapital() => throw null;
}
public class Map : global::MySingleton<global::Map>
{
    public Map() { }
    public void @UpdateNationTilesOnMap(global::Nation @n) => throw null;
}
public class MySingletonPersistent<T> : global::UnityEngine.MonoBehaviour where T : global::UnityEngine.Component
{
    public static T @Instance;
    public MySingletonPersistent() { }
}
public class MySingleton<T> : global::UnityEngine.MonoBehaviour where T : global::UnityEngine.Component
{
    public static T @Instance;
    public MySingleton() { }
}
public class Nation : global::NationBase
{
    public global::System.Collections.Generic.List<global::City> @cities;
    public global::System.Collections.Generic.List<global::Nation> @neighbours;
    public global::NationLogic @nlogic;
    public global::System.Collections.Generic.HashSet<global::LandTile> @occupiedTiles;
    public global::System.Collections.Generic.HashSet<global::LandTile> @tiles;
    public global::System.Collections.Generic.List<global::War> @wars;
    public Nation() { }
    public global::System.Int32 @StoredBns { get => throw null; set { } }
    public global::System.Collections.Generic.List<global::System.Int32> @GetWarEnemies() => throw null;
    public global::System.Boolean @IsAtWar() => throw null;
    public global::System.Boolean @IsPuppet() => throw null;
}
public class NationBase
{
    public global::System.Boolean @ceLock;
    public global::System.Int32 @combatEfficiency;
    public global::System.Int32 @customBns;
    public global::System.Boolean @destroyed;
    public global::System.Collections.Generic.List<global::System.Int32> @puppetIds;
    public NationBase() { }
    public global::System.Int32 @Autonomy { get => throw null; set { } }
    public global::System.Int32 @Loyalty { get => throw null; set { } }
}
public class NationLogic : global::UnityEngine.MonoBehaviour
{
    public NationLogic() { }
}
public class Session : global::BaseStateMachine
{
    public static global::Session @Instance;
    public global::System.Boolean @activeStateOn;
    public global::System.Boolean @gamePaused;
    public global::System.Single @gameSpeed;
    public Session() { }
    public global::Nation @selectedNation { get => throw null; }
}
public static class Settings
{
    public static global::System.Int32 @nukeSize;
}
public class War
{
    public global::System.Single @targetLength;
    public War() { }
}
public class WorldAISettings : global::MySingletonPersistent<global::WorldAISettings>
{
    public global::AISettings @aiSettings;
    public WorldAISettings() { }
}
