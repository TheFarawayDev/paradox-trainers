// The world: time, weather, events and progress. And the game: the world's difficulty.
using Terraria;
using Terraria.GameContent.Events;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        private static void RegisterWorld()
        {
            Choice(WORLD, "time_choice");
            Button(WORLD, "set_time", () =>
            {
                switch (PickedOf("time_choice", "dawn", "noon", "dusk", "midnight"))
                {
                    case 0: Main.dayTime = true; Main.time = 0; break;
                    case 1: Main.dayTime = true; Main.time = 27000; break;
                    case 2: Main.dayTime = false; Main.time = 0; break;
                    case 3: Main.dayTime = false; Main.time = 16200; break;
                }
            });
            Entry freeze = Flag(WORLD, "freeze_time");
            new Held<double>(() => World, o => Main.time, (o, v) => Main.time = v, () => freeze.On, v => v);

            Button(WORLD, "start_rain", () => Main.StartRain());
            Button(WORLD, "stop_rain", () => Main.StopRain());
            Button(WORLD, "start_sandstorm", () => Hidden.Sandstorm(true));
            Button(WORLD, "stop_sandstorm", () => Hidden.Sandstorm(false));
            Button(WORLD, "start_slime_rain", () => Main.StartSlimeRain());
            Button(WORLD, "blood_moon", () =>
            {
                if (Main.dayTime) Tell("A Blood Moon can only rise at night.", false);
                else Main.bloodMoon = true;
            });
            Button(WORLD, "solar_eclipse", () =>
            {
                if (!Main.dayTime) Tell("A Solar Eclipse can only happen during the day.", false);
                else Main.eclipse = true;
            });
            Choice(WORLD, "invasion_choice");
            Button(WORLD, "start_invasion", () =>
            {
                int pick = PickedOf("invasion_choice", "GoblinArmy", "SnowLegion", "PirateInvasion", "MartianMadness", "pumpkin_moon", "frost_moon");
                if (pick < 0) return;
                if (pick >= 4 && Main.dayTime)
                {
                    Tell("The Pumpkin Moon and the Frost Moon can only rise at night.", false);
                    return;
                }
                if (pick == 4) Main.startPumpkinMoon();
                else if (pick == 5) Main.startSnowMoon();
                else Main.StartInvasion(Id("InvasionID", new[] { "GoblinArmy", "SnowLegion", "PirateInvasion", "MartianMadness" }[pick]));
            });
            Button(WORLD, "stop_events", () =>
            {
                Main.invasionType = 0;
                Main.invasionSize = 0;
                Main.bloodMoon = false;
                Main.eclipse = false;
                Main.stopMoonEvent();
                Tell("Every event is over.");
            });
            Button(WORLD, "party", () => BirthdayParty.ToggleManualParty());
            Button(WORLD, "drop_meteor", () =>
            {
                if (!WorldGen.dropMeteor()) Tell("No meteor could land right now.", false);
            });
            Button(WORLD, "reveal_map", () =>
            {
                for (int x = 0; x < Main.maxTilesX; x++)
                    for (int y = 0; y < Main.maxTilesY; y++)
                        Main.Map.UpdateLighting(x, y, 255);
                Main.refreshMap = true;
                Tell("The whole map is revealed.");
            });
            Button(WORLD, "start_hardmode", () =>
            {
                if (Main.hardMode) Tell("This world is in Hardmode already.", false);
                else WorldGen.StartHardmode(true);
            });
            Button(WORLD, "bosses_defeated", () =>
            {
                NPC.downedSlimeKing = NPC.downedBoss1 = NPC.downedBoss2 = NPC.downedBoss3 = NPC.downedQueenBee = NPC.downedDeerclops = true;
                NPC.downedQueenSlime = NPC.downedMechBoss1 = NPC.downedMechBoss2 = NPC.downedMechBoss3 = NPC.downedMechBossAny = true;
                NPC.downedPlantBoss = NPC.downedGolemBoss = NPC.downedFishron = NPC.downedEmpressOfLight = NPC.downedAncientCultist = true;
                NPC.downedMoonlord = true;
                Tell("Every boss counts as defeated in this world.");
            });
        }

        private static void RegisterGame()
        {
            Choice(GAME, "world_difficulty_choice");
            Button(GAME, "set_world_difficulty", () =>
            {
                int d = PickedOf("world_difficulty_choice", "classic", "expert", "master");
                if (d < 0) return;
                if (Main.GameMode == 3)
                {
                    Tell("A Journey world keeps its difficulty.", false);
                    return;
                }
                Main.GameMode = d;
                Tell("The world's difficulty is changed. It is saved with the world.");
            });
        }
    }
}
