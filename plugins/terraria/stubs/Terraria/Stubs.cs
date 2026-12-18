// Written by stubgen from the members the helper uses (see ../../README.md). Not the game's code:
// names and shapes only, so the helper builds without the game.
#pragma warning disable CS0067, CS0626, CS0649, CS0169, CS0414, CS8618

namespace Terraria
{
    public abstract class Entity
    {
        public global::System.Int32 width;
        public global::System.Int32 height;
        public global::System.Int32 whoAmI;
        public global::System.Int32 direction;
    }
    public class Item
    {
        public global::System.Int32 type;
        public global::System.Int32 stack;
        public void SetDefaults(global::System.Int32 Type, global::Terraria.GameContent.Items.ItemVariant variant = default) => throw null;
        public global::System.Int32 ammo;
        public void TurnToAir() => throw null;
        public global::System.Int32 maxStack;
        public global::System.Boolean Prefix(global::System.Int32 prefixWeWant) => throw null;
        public global::System.Boolean autoReuse;
        public global::System.Int32 useTime;
        public global::System.Int32 useAnimation;
    }
    public class Main
    {
        public static global::System.Boolean gameMenu;
        public static global::Terraria.Player[] player;
        public static global::System.Int32 netMode;
        public static global::System.Int32 myPlayer;
        public static void NewText(global::System.String newText, global::System.Byte R = 255, global::System.Byte G = 255, global::System.Byte B = 255) => throw null;
        public static global::System.Boolean[] debuff;
        public static global::Terraria.NPC[] npc;
        public static global::Terraria.Main instance;
        public static global::System.Boolean dayTime;
        public static global::System.Double time;
        public static void StartRain(global::System.Boolean instant = false, global::System.Single? strengthOverride = default, global::System.Boolean guaranteeCoinRain = false) => throw null;
        public static void StopRain(global::System.Boolean instant = false) => throw null;
        public static void StartSlimeRain(global::System.Boolean announce = true) => throw null;
        public static global::System.Boolean bloodMoon;
        public static global::System.Boolean eclipse;
        public static void startPumpkinMoon() => throw null;
        public static void startSnowMoon() => throw null;
        public static void StartInvasion(global::System.Int32 type = 1) => throw null;
        public static global::System.Int32 invasionType;
        public static global::System.Int32 invasionSize;
        public static void stopMoonEvent() => throw null;
        public static global::Terraria.Map.WorldMap Map;
        public static global::System.Int32 maxTilesY;
        public static global::System.Int32 maxTilesX;
        public static global::System.Boolean refreshMap;
        public static global::System.Boolean hardMode;
        public static global::Terraria.GameContent.Creative.CreativeUnlocksTracker LocalPlayerCreativeTracker { get => throw null; }
        public static global::System.Int32 GameMode { get => throw null; set { } }
        public static event global::System.Action OnTickForThirdPartySoftwareOnly { add { } remove { } }
    }
    public class NPC : global::Terraria.Entity
    {
        public global::System.Boolean active;
        public global::System.Boolean friendly;
        public global::System.Boolean townNPC;
        public global::System.Boolean immortal;
        public global::System.Boolean dontTakeDamage;
        public global::System.Int32 lifeMax;
        public global::System.Int32 life;
        public void HitEffect(global::System.Int32 hitDirection = 0, global::System.Double dmg = 10d) => throw null;
        public void checkDead() => throw null;
        public static global::System.Boolean downedDeerclops;
        public static global::System.Boolean downedQueenBee;
        public static global::System.Boolean downedBoss3;
        public static global::System.Boolean downedBoss2;
        public static global::System.Boolean downedBoss1;
        public static global::System.Boolean downedSlimeKing;
        public static global::System.Boolean downedMechBossAny;
        public static global::System.Boolean downedMechBoss3;
        public static global::System.Boolean downedMechBoss2;
        public static global::System.Boolean downedMechBoss1;
        public static global::System.Boolean downedQueenSlime;
        public static global::System.Boolean downedAncientCultist;
        public static global::System.Boolean downedEmpressOfLight;
        public static global::System.Boolean downedFishron;
        public static global::System.Boolean downedGolemBoss;
        public static global::System.Boolean downedPlantBoss;
        public static global::System.Boolean downedMoonlord;
        public NPC() { }
        public void SetDefaults(global::System.Int32 Type, global::Terraria.NPCSpawnParams spawnparams = default) => throw null;
        public global::System.Boolean boss;
        public static void SpawnOnPlayer(global::System.Int32 plr, global::System.Int32 npcType, global::System.Single ai0 = 0f, global::System.Single ai1 = 0f, global::System.Single ai2 = 0f, global::System.Single ai3 = 0f) => throw null;
        public static global::Terraria.DataStructures.IEntitySource GetSpawnSourceForNaturalSpawn() => throw null;
        public static global::System.Int32 NewNPC(global::Terraria.DataStructures.IEntitySource source, global::System.Int32 X, global::System.Int32 Y, global::System.Int32 Type, global::System.Int32 Start = 0, global::System.Single ai0 = 0f, global::System.Single ai1 = 0f, global::System.Single ai2 = 0f, global::System.Single ai3 = 0f, global::System.Int32 Target = 255) => throw null;
    }
    public struct NPCSpawnParams
    {
    }
    public class Player : global::Terraria.Entity
    {
        public global::System.Boolean active;
        public global::System.Boolean dead;
        public global::System.Int32 itemAnimation;
        public global::System.Int32 itemTime;
        public global::Terraria.Item[] inventory;
        public global::System.Byte difficulty;
        public global::System.Int32[] buffType;
        public global::System.Int32[] buffTime;
        public void DelBuff(global::System.Int32 b) => throw null;
        public global::Terraria.DataStructures.IEntitySource GetItemSource_OpenItem(global::System.Int32 itemType) => throw null;
        public void QuickSpawnItem(global::Terraria.DataStructures.IEntitySource source, global::System.Int32 item, global::System.Int32 stack = 1) => throw null;
        public global::System.Int32 statLife;
        public global::System.Int32 statLifeMax2;
        public global::System.Int32 statMana;
        public global::System.Int32 statManaMax2;
        public global::System.Int32 breathMax;
        public global::System.Int32 breath;
        public global::System.Int32 wingTimeMax;
        public global::System.Single wingTime;
        public global::System.Int32 rocketTimeMax;
        public global::System.Int32 rocketTime;
        public global::System.Int32 fallStart;
        public global::System.Int32 potionDelay;
        public global::System.Int32 respawnTimer;
        public void AddBuff(global::System.Int32 type, global::System.Int32 time, global::System.Boolean fromNetPvP = false) => throw null;
        public global::System.Int32 statLifeMax;
        public global::System.Int32 statManaMax;
        public global::System.Int32 anglerQuestsFinished;
        public void RemoveAllGrapplingHooks() => throw null;
        public void Spawn(global::Terraria.PlayerSpawnContext context) => throw null;
        public void Shellphone_Spawn() => throw null;
        public global::System.Boolean extraAccessory;
        public global::System.Boolean usedAmbrosia;
        public global::System.Boolean usedGummyWorm;
        public global::System.Boolean usedGalaxyPearl;
        public global::System.Boolean usedArcaneCrystal;
        public global::System.Boolean usedAegisFruit;
        public global::System.Boolean usedAegisCrystal;
        public global::System.Boolean ateArtisanBread;
        public global::System.Boolean unlockedBiomeTorches;
        public global::System.Boolean unlockedSuperCart;
        public global::Terraria.Item HeldItem { get => throw null; }
        public global::System.Int32 selectedItem { get => throw null; }
    }
    public enum PlayerSpawnContext : global::System.Int32
    {
        ReviveFromDeath = 0,
        SpawningIntoWorld = 1,
        RecallFromItem = 2,
        TeamSwap = 3,
    }
    public class WorldGen
    {
        public static global::System.Boolean dropMeteor(global::System.Boolean spawnUnderGround = false) => throw null;
        public static void StartHardmode(global::System.Boolean force = false) => throw null;
    }
}

namespace Terraria.DataStructures
{
    public interface IEntitySource
    {
    }
}

namespace Terraria.GameContent.Creative
{
    public class CreativeItemSacrificesCatalog
    {
        public static global::Terraria.GameContent.Creative.CreativeItemSacrificesCatalog Instance;
        public global::System.Boolean TryGetSacrificeCountCapToUnlockInfiniteItems(global::System.Int32 itemId, out global::System.Int32 amountNeeded) => throw null;
    }
    public class CreativePowerManager
    {
        public static global::Terraria.GameContent.Creative.CreativePowerManager Instance;
        public T GetPower<T>() => throw null;
    }
    public class CreativePowers
    {
        public abstract class APerPlayerTogglePower
        {
            public global::System.Boolean IsEnabledForPlayer(global::System.Int32 playerIndex) => throw null;
            public void SetEnabledState(global::System.Int32 playerIndex, global::System.Boolean state) => throw null;
        }
        public class GodmodePower : global::Terraria.GameContent.Creative.CreativePowers.APerPlayerTogglePower
        {
        }
    }
    public class CreativeUnlocksTracker
    {
        public global::Terraria.GameContent.Creative.ItemsSacrificedUnlocksTracker ItemSacrifices;
    }
    public class ItemsSacrificedUnlocksTracker
    {
        public global::System.Int32 GetSacrificeCount(global::System.Int32 itemId) => throw null;
        public void RegisterItemSacrifice(global::System.Int32 itemId, global::System.Int32 amount, global::System.String teammateName = default) => throw null;
    }
}

namespace Terraria.GameContent.Events
{
    public class BirthdayParty
    {
        public static void ToggleManualParty() => throw null;
    }
}

namespace Terraria.GameContent.Items
{
    public class ItemVariant
    {
    }
}

namespace Terraria.Map
{
    public class WorldMap
    {
        public global::System.Boolean UpdateLighting(global::System.Int32 x, global::System.Int32 y, global::System.Byte light) => throw null;
    }
}
