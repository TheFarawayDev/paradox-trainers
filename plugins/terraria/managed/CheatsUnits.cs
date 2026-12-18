// Enemies and other creatures: town folk, critters and bosses are told apart from enemies.
using System;
using System.Collections.Generic;
using Terraria;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        // Of type object, so registering never needs the game (the tests run it without).
        private static readonly Dictionary<object, object> frozenAt = new Dictionary<object, object>();

        private static void RegisterUnits()
        {
            Button(UNITS, "kill_enemies", () =>
            {
                int n = 0;
                foreach (NPC npc in Enemies())
                {
                    npc.life = 0;
                    npc.HitEffect();
                    npc.checkDead();
                    n++;
                }
                Tell(n == 1 ? "1 enemy killed." : n + " enemies killed.");
            });
            Flag(UNITS, "one_hit_kills", each: () =>
            {
                foreach (NPC npc in Enemies())
                    if (npc.life > 1) npc.life = 1;
            });
            Flag(UNITS, "freeze_enemies", each: () =>
            {
                var now = new HashSet<NPC>(Enemies());
                foreach (object npc in new List<object>(frozenAt.Keys))
                    if (!(npc is NPC n && now.Contains(n))) frozenAt.Remove(npc);
                foreach (NPC npc in now)
                {
                    if (!frozenAt.TryGetValue(npc, out object at)) frozenAt[npc] = Hidden.Position(npc);
                    else Hidden.SetPosition(npc, at);
                    Hidden.Stop(npc);
                }
            }, switched: on => frozenAt.Clear());

            // How often enemies appear and how many there can be at once: the game's own base numbers.
            Entry none = Flag(UNITS, "no_spawns");
            Entry more = Flag(UNITS, "more_spawns");
            new Held<int>(() => none.On || more.On ? World : null, o => Hidden.MaxSpawns, (o, v) => Hidden.MaxSpawns = v, () => none.On || more.On,
                v => none.On ? 0 : v * 4);
            new Held<int>(() => more.On && !none.On ? World : null, o => Hidden.SpawnRate, (o, v) => Hidden.SpawnRate = v, () => more.On && !none.On,
                v => Math.Max(1, v / 10));

            Choice(UNITS, "npc_choice");
            Entry count = Setting(UNITS, "npc_count", 1, Kind.Int);
            Button(UNITS, "spawn_npc", () =>
            {
                int type = Picked("npc_choice", "NPCID");
                if (type <= 0) return;
                var sample = new NPC();
                sample.SetDefaults(type);
                int n = Math.Max(1, Math.Min(50, (int)count.Value));
                for (int i = 0; i < n; i++)
                {
                    // Bosses come the way their summoning items bring them; the rest beside the player.
                    if (sample.boss) NPC.SpawnOnPlayer(me.whoAmI, type);
                    else
                    {
                        int x = (int)Hidden.X(me) + me.width / 2 + (me.direction >= 0 ? 160 : -160) + 8 * i;
                        NPC.NewNPC(NPC.GetSpawnSourceForNaturalSpawn(), x, (int)Hidden.Y(me) + me.height, type);
                    }
                }
            }, Alive);
            Button(UNITS, "heal_town", () =>
            {
                foreach (NPC npc in Main.npc)
                    if (npc != null && npc.active && npc.townNPC) npc.life = npc.lifeMax;
                Tell("The townsfolk are healed.");
            });
        }

        // Active creatures that fight the player: not town folk, critters or target dummies.
        private static List<NPC> Enemies()
        {
            var all = new List<NPC>();
            foreach (NPC npc in Main.npc)
                if (npc != null && npc.active && !npc.friendly && !npc.townNPC && !npc.immortal && !npc.dontTakeDamage && npc.lifeMax > 5)
                    all.Add(npc);
            return all;
        }
    }
}
