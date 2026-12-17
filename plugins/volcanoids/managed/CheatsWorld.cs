// The island: eruptions, time, threat, deposits, map and story.
using System;
using System.Linq;
using UnityEngine;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static bool OnIsland() => Island.Current != null && Island.Current.State != null;
        private static bool HasThreat() => CogThreatLevel.Instance != null;

        private static void SetTime(float part) => Hidden.IslandTime.SetValue(Island.Current, Mathf.Clamp(part, 0f, 0.9999f));

        private static MapMemory Map()
        {
            var reveal = Me.GetComponentInChildren<SurfaceMapReveal>(true);
            if (reveal != null && reveal.Memory != null) return reveal.Memory;
            return Island.Current != null ? Island.Current.GetComponentInChildren<MapMemory>(true) : null;
        }

        private static void Show(bool all)
        {
            MapMemory m = Map();
            if (m == null) return;
            if (all) m.RevealAll();
            else m.ClearAll();
        }

        private static void RegisterWorld()
        {
            // The phase before an eruption never ends, so no eruption follows.
            Flag(WORLD, "no_eruptions", null, () =>
            {
                Island i = Island.Current;
                if (i == null || i.NextState == null) return;
                if (i.NextState == i.BeforeEruptionState || i.NextState == i.EruptionState) SetTime(0f);
            });
            Button(WORLD, "erupt_now", () =>
            {
                Island i = Island.Current;
                for (int n = 0; n < i.States.Count; n++)
                    if (i.States[n] == i.EruptionState)
                    {
                        i.SetState(n);
                        return;
                    }
            }, OnIsland);
            Button(WORLD, "next_phase", () => Island.Current.SetState(Island.Current.NextStateIndex), OnIsland);
            Button(WORLD, "restart_phase", () => SetTime(0f), OnIsland);
            Number(WORLD, "phase_time", Kind.Int, () => Island.Current.StateRemainingTime, v => SetTime(1f - (float)v / Island.Current.State.LengthSeconds), OnIsland);
            Entry stop = Flag(WORLD, "freeze_island"), speed = Setting(WORLD, "island_speed", 1);
            new Held<float>(Rules, o => ((DevSettings)o).IslandTimeMultiplier, (o, v) => ((DevSettings)o).IslandTimeMultiplier = v,
                () => stop.On || speed.Value != 1, v => stop.On ? 0f : v * (float)speed.Value);

            Number(WORLD, "threat", Kind.Int, () => 100 * CogThreatLevel.Instance.Level, v => CogThreatLevel.Instance.Level = Mathf.Clamp01((float)v / 100f), HasThreat);
            Flag(WORLD, "no_threat", () =>
            {
                if (HasThreat() && CogThreatLevel.Instance.Level > 0f) CogThreatLevel.Instance.Level = 0f;
            });
            Button(WORLD, "start_hunt", () => CogHunt.Instance.SetStartTime(Time.time), () => CogHunt.Instance != null && !CogHunt.IsActive);
            Button(WORLD, "end_hunt", () => CogHunt.Instance.Expire(), () => CogHunt.Instance != null && CogHunt.IsActive);

            Button(WORLD, "regrow_deposits", () => IslandDepositRegeneration.RegenerateCycle(), OnIsland);
            Button(WORLD, "reveal_map", () => Show(true), () => Map() != null);
            Button(WORLD, "hide_map", () => Show(false), () => Map() != null);

            Choice(WORLD, "story_choice");
            Button(WORLD, "set_story", () =>
            {
                uint h = Host.Find("story_choice").Picked;
                for (int n = 0; n <= 4; n++)
                    if (Host.Key32("caves_" + n) == h)
                    {
                        GameProgression.SetProgression(n);
                        return;
                    }
                Tell("Choose something first.", false);
            }, OnIsland);
        }
    }
}
