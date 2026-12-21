// The world's own difficulty settings, game speed, saving and the rest.
using System;
using System.Linq;
using UnityEngine;
using UnityEngine.Networking;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static void Difficulty(string id, Func<GameSettings, float> get, Action<GameSettings, float> set, float least = 0f) =>
            Number(GAME, id, Kind.Float, () => get(GameSettings.Current), v =>
            {
                set(GameSettings.Current, Math.Max(least, (float)v));
                SettingsBase<GameSettings>.RaiseChanged();
            }, () => GameSettings.Current != null);

        // The game stops time in its menus; only a running game is sped up or slowed down.
        private sealed class Speed : Keep
        {
            private readonly Entry entry;
            private bool changed;

            public Speed(Entry e) => entry = e;

            protected override void Apply()
            {
                if (entry.Value == 1)
                {
                    Undo();
                    return;
                }
                float want = Mathf.Clamp((float)entry.Value, 0.05f, 20f);
                if (Time.timeScale <= 0f || Time.timeScale == want) return;
                Time.timeScale = want;
                changed = true;
            }

            protected override void Undo()
            {
                if (!changed || Time.timeScale <= 0f) return;
                Time.timeScale = 1f;
                changed = false;
            }
        }

        private static void RegisterGame()
        {
            new Speed(Setting(GAME, "game_speed", 1));
            Difficulty("damage_to_you", g => g.PlayerIncomingDamage, (g, v) => g.PlayerIncomingDamage = v);
            Difficulty("damage_to_cogs", g => g.EnemyIncomingDamage, (g, v) => g.EnemyIncomingDamage = v);
            Difficulty("cog_respawn", g => g.EnemyRespawnRate, (g, v) => g.EnemyRespawnRate = v, 0.01f);
            Difficulty("eruption_frequency", g => g.EruptionFrequency, (g, v) => g.EruptionFrequency = v, 0.05f);
            Difficulty("deposit_richness", g => g.DepositRichness, (g, v) => g.DepositRichness = v);

            Switch(GAME, "unlock_quests", r => r.UnlockQuests, (r, v) => r.UnlockQuests = v);
            Button(GAME, "save_now", () => Me.GetComponentInChildren<PlayerSaving>(true).QuickSave(), () =>
            {
                PlayerSaving s = Me.GetComponentInChildren<PlayerSaving>(true);
                return s != null && s.CanSave;
            });
        }
    }
}
