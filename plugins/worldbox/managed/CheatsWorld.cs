// Cities, kingdoms, the ages of the world, and the game itself.
using System.Linq;

namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        private static MapStats Map() => World.world != null ? Hidden.Stats(World.world) : null;

        private static void RegisterWorld()
        {
            Switch(WORLD, "fast_construction", DebugOption.CityFastConstruction);
            Switch(WORLD, "fast_upgrades", DebugOption.CityFastUpgrades);
            Switch(WORLD, "unlimited_houses", DebugOption.CityUnlimitedHouses);
            Switch(WORLD, "fast_borders", DebugOption.CityFastZonesGrowth);
            Switch(WORLD, "unlimited_range", DebugOption.CityUnlimitedZoneRange);
            Button(WORLD, "end_wars", () =>
            {
                World.world.wars.stopAllWars();
                Tell("Every war is over.");
            });
            Flag(WORLD, "no_wars", run: () =>
            {
                if (!Host.Every(4)) return;
                if (World.world.wars.getActiveWars().Any()) World.world.wars.stopAllWars();
            });

            Choice(WORLD, "age_choice");
            Button(WORLD, "set_age", () =>
            {
                WorldAgeAsset age = Picked("age_choice", AssetManager.era_library.list);
                if (age == null) return;
                WorldAgeManager m = Hidden.AgesOf(World.world);
                m.setAgeToSlot(age, m.getCurrentSlotIndex());
            });
            Button(WORLD, "next_age", () => Hidden.AgesOf(World.world).startNextAge());
            Entry pause = Flag(WORLD, "pause_ages");
            new Held<bool>(() => Map(), o => ((MapStats)o).is_world_ages_paused, (o, v) => ((MapStats)o).is_world_ages_paused = v, () => pause.On, v => true);
            Times(WORLD, "age_speed", Map, m => m.world_ages_speed_multiplier, (m, v) => m.world_ages_speed_multiplier = v);
        }

        private static void RegisterGame()
        {
            Times(GAME, "game_speed", () => Config.time_scale_asset, t => t.multiplier, (t, v) => t.multiplier = v);
            Flag(GAME, "sonic_speed", switched: on => DebugConfig.setOption(DebugOption.SonicSpeed, on));
            Entry saves = Flag(GAME, "no_autosaves");
            new Held<bool>(() => Game, o => Config.autosaves, (o, v) => Config.autosaves = v, () => saves.On, v => false);
        }
    }
}
