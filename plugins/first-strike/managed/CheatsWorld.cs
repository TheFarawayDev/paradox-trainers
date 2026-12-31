// The other powers, and the match itself.
using System.Collections.Generic;
using Blind.MVRP.Storage;
using Blindflug.Bots;
using Blindflug.Diplomacy;
using Blindflug.Game.Session;
using Blindflug.Nations;
using Blindflug.Rockets;
using Blindflug.Rockets.Offenders;
using Blindflug.Superpowers;
using UnityEngine;

namespace ParadoxFirstStrike
{
    internal static partial class Cheats
    {
        private static void RegisterWorld()
        {
            Flag(WORLD, "freeze_enemies");
            new Held<bool>(() => Get<IBotOverrides>(), o => ((IBotOverrides)o).Freeze, (o, v) => ((IBotOverrides)o).Freeze = v,
                () => Host.IsOn("freeze_enemies"), v => true);
            Flag(WORLD, "shoot_down", each: ShootDown);
            Flag(WORLD, "one_hit");
            Button(WORLD, "empty_silos", EmptySilos);
            Button(WORLD, "peace", Peace, () => Get<IDiplomacyCheats>() != null && Get<ISingletonStorage<IWorldDiplomacy>>()?.Value != null);
        }

        private static void ShootDown()
        {
            List<IOffender> coming = null;
            foreach (IOffender o in All<IOffender>())
            {
                if (o.OwnerId == MyId || o.HitPoints <= 0f || !AimsAtMe(o)) continue;
                coming = coming ?? new List<IOffender>();
                coming.Add(o);
            }
            if (coming != null)
                foreach (IOffender o in coming) o.HitPoints = 0f;
        }

        private static bool AimsAtMe(IOffender o)
        {
            if (!((object)o.DamageDistribution is IEnumerable<KeyValuePair<int, int>> hits)) return false;
            foreach (KeyValuePair<int, int> hit in hits)
                if (IsMine(hit.Key)) return true;
            return false;
        }

        private static void EmptySilos()
        {
            foreach (ISuperpower p in Rivals())
                foreach (INation n in NationsOf(p))
                    foreach (Silo s in n.Silos.SiloArray) s.ReadyCount = 0;
        }

        private static void Peace()
        {
            List<ISuperpower> all = Rivals();
            if (all.Count == 0) return;
            all.Insert(0, mine);
            Get<IDiplomacyCheats>().ForgeTreaty(all);
        }

        private static void RegisterGame()
        {
            new HeldKey();
            Flag(GAME, "always_scan");
            new Held<bool>(() => session, o => ((IGameSession)o).IsScanning, (o, v) => ((IGameSession)o).IsScanning = v,
                () => Host.IsOn("always_scan"), v => true);
            Entry speed = Setting(GAME, "game_speed", Kind.Float, 1);
            object clock = new object();
            // The game keeps its own pause and fast forward apart from Unity's clock, so both still work.
            new Held<float>(() => clock, o => Time.timeScale, (o, v) => Time.timeScale = v,
                () => speed.Value != 1, v => v * Mathf.Clamp((float)speed.Value, 0.1f, 10f));
            Button(GAME, "win_war", () =>
            {
                foreach (ISuperpower p in Rivals()) p.IsAlive = false;
            });
        }
    }
}
