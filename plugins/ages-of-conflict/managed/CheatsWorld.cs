// Wars, alliances and revolts everywhere, and the game itself.
using System;
using System.Collections.Generic;

namespace ParadoxAgesOfConflict
{
    internal static partial class Cheats
    {
        private static AISettings Rules() => MySingletonPersistent<WorldAISettings>.Instance != null ? MySingletonPersistent<WorldAISettings>.Instance.aiSettings : null;

        // One of the world's rules, held off while the cheat is on.
        private static void Never(Entry e, Func<AISettings, bool> get, Action<AISettings, bool> set) =>
            new Held<bool>(Rules, o => get((AISettings)o), (o, v) => set((AISettings)o, v), () => e.On, v => false);

        private static void RegisterWorld()
        {
            // A war whose time is up ends by itself in the same frame, peace deals and all.
            Button(WORLD, "end_my_wars", () =>
            {
                foreach (War w in new List<War>(mine.wars)) w.targetLength = -1;
            }, () => mine != null && mine.IsAtWar());
            Button(WORLD, "end_all_wars", () =>
            {
                foreach (War w in new List<War>(Events.activeWars)) w.targetLength = -1;
            });
            Never(Flag(WORLD, "no_new_wars"), s => s.startWars, (s, v) => s.startWars = v);
            Entry revolts = Flag(WORLD, "no_world_revolts");
            Never(revolts, s => s.revolts, (s, v) => s.revolts = v);
            Never(revolts, s => s.puppetRevolts, (s, v) => s.puppetRevolts = v);
            Entry allies = Flag(WORLD, "no_new_alliances");
            Never(allies, s => s.createAlliances, (s, v) => s.createAlliances = v);
            Never(allies, s => s.joinAlliances, (s, v) => s.joinAlliances = v);
            Entry annex = Flag(WORLD, "winner_takes_all");
            new Held<bool>(Rules, o => ((AISettings)o).alwaysAnnex, (o, v) => ((AISettings)o).alwaysAnnex = v, () => annex.On, v => true);
        }

        private static void RegisterGame()
        {
            Number(GAME, "game_speed", Kind.Float, () => Session.Instance.gameSpeed, v =>
            {
                Session.Instance.gameSpeed = (float)v;
                if (!Session.Instance.gamePaused) UnityEngine.Time.timeScale = (float)v;
            });
            Number(GAME, "nuke_size", Kind.Int, () => Settings.nukeSize, v => Settings.nukeSize = (int)v);
        }
    }
}
