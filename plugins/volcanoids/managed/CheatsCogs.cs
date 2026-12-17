// The cogs: their crews, their drillships and their missions.
using System;
using System.Linq;
using UnityEngine;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static void Wreck(TrainWagons w)
        {
            TrainRuntime r = w.GetComponent<TrainRuntime>();
            if (r == null) return;
            foreach (Health h in Modules(r))
                if (h != null && !h.IsDead) h.SetHealthLevel(0f, Me, DamageType.Unknown);
        }

        private static void RegisterCogs()
        {
            Switch(UNITS, "freeze_cogs", r => r.DisableAI, (r, v) => r.DisableAI = v);
            Switch(UNITS, "turrets_off", r => r.DisableTurrets, (r, v) => r.DisableTurrets = v);
            Switch(UNITS, "no_new_cogs", r => r.DisableAgentSpawner, (r, v) => r.DisableAgentSpawner = v);
            Switch(UNITS, "no_new_cogships", r => r.DisableDrillshipSpawner, (r, v) => r.DisableDrillshipSpawner = v);
            Entry sight = Setting(UNITS, "cog_range", 1);
            new Held<float>(Rules, o => ((DevSettings)o).AIMaxRangeMultiplier, (o, v) => ((DevSettings)o).AIMaxRangeMultiplier = v, () => sight.Value != 1, v => v * (float)sight.Value);
            new Held<float>(Rules, o => ((DevSettings)o).AIEffectiveRangeMultiplier, (o, v) => ((DevSettings)o).AIEffectiveRangeMultiplier = v, () => sight.Value != 1, v => v * (float)sight.Value);

            Button(UNITS, "kill_cogs", () =>
            {
                int n = 0;
                foreach (CogHealth h in Every<CogHealth>())
                {
                    if (h.IsDead) continue;
                    h.SetHealthLevel(0f, Me, DamageType.Unknown);
                    n++;
                }
                Tell(n > 0 ? "Cogs destroyed: " + n + "." : "There are no cogs around.", n > 0);
            });
            Button(UNITS, "wreck_nearest", () =>
            {
                TrainWagons w = NearestStranger(true);
                if (w != null) Wreck(w);
                else Tell("There is no cog drillship around.", false);
            });
            Button(UNITS, "wreck_all", () =>
            {
                foreach (TrainWagons w in Every<TrainWagons>())
                    if (w != ship && w.Crew != null && w.Crew.IsAiOwned) Wreck(w);
            });

            // Both kinds of mission count down by themselves.
            Entry hold = Flag(UNITS, "freeze_missions");
            new HeldAll<float>(() => Every<DrillshipMissionInfo>(), o => (float)Hidden.MissionTime.GetValue(o), (o, v) => Hidden.MissionTime.SetValue(o, v), () => hold.On, v => v);
            new HeldAll<float>(() => Every<CogWorkMission>(), o => (float)Hidden.WorkTime.GetValue(o), (o, v) => Hidden.WorkTime.SetValue(o, v), () => hold.On, v => v);
            Button(UNITS, "more_mission_time", () =>
            {
                foreach (DrillshipMissionInfo m in Every<DrillshipMissionInfo>()) Hidden.MissionTime.SetValue(m, m.RemainingTime + 300f);
                foreach (CogWorkMission m in Every<CogWorkMission>()) Hidden.WorkTime.SetValue(m, m.RemainingTime + 300f);
            });
            Button(UNITS, "end_missions", () =>
            {
                foreach (DrillshipMissionInfo m in Every<DrillshipMissionInfo>()) m.Expire();
            });
        }
    }
}
