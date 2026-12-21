// The drillship, its drones and its upgrades.
using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.Networking;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static readonly string[] drills = { "DrillT1_Copper", "DrillT2_Hardened", "DrillT3_Corundum", "DrillT4_Diamond" };
        private static readonly string[] hulls = { "HullT1_Copper", "HullT2_Reinforced", "HullT3_Steel", "HullT4_Titanium" };
        private static readonly string[] tracks = { "TracksT1_Basic", "TracksT2_Modified", "TracksT3_Improved", "TracksT4_Advanced" };
        private static readonly string[] engines = { "EngineUpgrade1", "EngineUpgrade2", "EngineUpgrade3", "EngineUpgrade4", "EngineUpgrade5" };
        private static readonly string[] cores =
        {
            "ShipCoreUpgrade1", "ShipCoreUpgrade2", "ShipCoreUpgrade3", "ShipCoreUpgradeOverride1", "ShipCoreUpgradeOverride2", "ShipCoreUpgradeOverride3",
        };
        private static readonly string[] extras =
        {
            "UpgradeStarterProduction", "UpgradeStarterRefinery", "UpgradeStarterResearch", "UpgradeBasicProduction", "UpgradeBasicRefinery", "UpgradeBasicResearch",
            "UpgradeAdvancedProduction", "UpgradeAdvancedRefinery", "UpgradeAdvancedResearch", "DrillshipViewUpgrade", "RemoteControlUpgrade",
        };

        private static void Level<T>(string id, string[] names, Func<T> get, Action<T> set) where T : ItemDefinition =>
            Number(UNITS, id, Kind.Int, () => get() != null ? Array.IndexOf(names, get().name) + 1 : 0, v =>
            {
                T item = Item(names[Math.Max(1, Math.Min(names.Length, (int)v)) - 1]) as T;
                if (item != null) set(item);
            }, HasShip);

        private static List<Health> Modules(TrainRuntime of)
        {
            var all = new List<Health>();
            foreach (Health h in of.HealthObjects) all.Add(h);
            return all;
        }

        private static void Fix(TrainRuntime of)
        {
            foreach (Health h in Modules(of))
                if (h != null && !h.IsDead && h.Level < 1f) h.Level = 1f;
        }

        private static IEnumerable<LandingSite> Free() => Every<LandingSite>().Where(s => s.Train == null);

        private static void Land(LandingSite site)
        {
            if (site == null || site.Train != null && site.Train != ship.Train)
            {
                Tell("There is no free place to surface there.", false);
                return;
            }
            bool aboard = ship.HasPlayerInside();
            ship.Train.Teleport(site, TrainState.Deploy, true);
            if (aboard) PlayerSafeGuard.ResetPlayer(Me);
            Tell("Your drillship is at " + site.Name + ".");
        }

        private static void NewDrillship()
        {
            Train model = Every<ClaimDrillshipSpawner>().SelectMany(s => s.Prefabs.ToArray()).FirstOrDefault(t => t != null);
            if (model == null && RuntimeAssetDatabase.TryGetPrefab(GUID.Parse("84875d8aec513204ab51a352da19d43e"), out GameObject prefab)) model = prefab.GetComponent<Train>();
            LandingSite site = Free().OrderBy(Far).FirstOrDefault();
            if (model == null || site == null)
            {
                Tell("There is no free place for a drillship.", false);
                return;
            }
            Train made = UnityEngine.Object.Instantiate(model);
            made.Teleport(site, TrainState.Deploy, true);
            made.GetComponent<TrainCrew>().Claim(Me);
            NetworkServer.Spawn(made.gameObject);
            Tell("Your drillship is at " + site.Name + ".");
        }

        private static void RegisterUnits()
        {
            Flag(UNITS, "infinite_energy", null, () =>
            {
                if (HasShip() && power.Energy < power.MaxEnergy) Hidden.Energy.SetValue(power, power.MaxEnergy);
            });
            Flag(UNITS, "infinite_fuel", () =>
            {
                if (!HasShip()) return;
                foreach (PowerPlant p in power.EnergyProducers)
                    if (p != null && p.StoredFuelEnergy < 2f * Math.Max(50f, p.EnergyPerSecond)) p.StoredFuelEnergy = 2f * Math.Max(50f, p.EnergyPerSecond);
            });

            Entry tough = Flag(UNITS, "invulnerable_drillship", null, () =>
            {
                if (HasShip()) Fix(power);
            });
            new HeldAll<int>(() => HasShip() ? Modules(power) : new List<Health>(), o => ((Health)o).MaxHP, (o, v) => { if (((Health)o).MaxHP != v) ((Health)o).MaxHP = v; },
                () => tough.On, v => 1000000000);
            Button(UNITS, "repair_drillship", () =>
            {
                foreach (DestroyedModule m in ship.GetComponentsInChildren<DestroyedModule>(true)) UnityEngine.Object.Destroy(m.gameObject);
                Fix(power);
            }, HasShip);
            Flag(UNITS, "no_overheating", null, () =>
            {
                DrillshipTemperature t = crew != null ? crew.GetComponentInChildren<DrillshipTemperature>(true) : null;
                if (t != null && t.Temperature > t.Redline * 0.5f) Hidden.Temperature.SetValue(t, t.Redline * 0.5f);
            });

            Entry any = Flag(UNITS, "travel_anywhere");
            new Held<int>(() => HasShip() ? parts : null, o => (int)Hidden.PassableArea.GetValue(o), (o, v) => Hidden.PassableArea.SetValue(o, v), () => any.On, v => 0x7FFFFFFF);
            Entry pace = Setting(UNITS, "surface_speed", 1);
            new Held<float>(Rules, o => ((DevSettings)o).SurfaceSpeed, (o, v) => ((DevSettings)o).SurfaceSpeed = v, () => pace.Value != 1, v => v * (float)pace.Value);
            new Held<float>(Rules, o => ((DevSettings)o).UndergroundSpeed, (o, v) => ((DevSettings)o).UndergroundSpeed = v, () => pace.Value != 1, v => v * (float)pace.Value);
            Button(UNITS, "arrive_now", () => Land(ship.Train.Target as LandingSite ?? ship.Train.ClosestLandingSite), () => HasShip() && !ship.Train.IsOnSurface);
            Button(UNITS, "bring_drillship", () => Land(Free().OrderBy(Far).FirstOrDefault()), HasShip);

            Level("drill_level", drills, () => parts.Drill, v => parts.Drill = v);
            Level("hull_level", hulls, () => parts.Hull, v => parts.Hull = v);
            Level("tracks_level", tracks, () => parts.Tracks, v => parts.Tracks = v);
            Level("engine_level", engines, () => parts.Engine, v => parts.Engine = v);
            Level("core_level", cores, () => parts.Core, v => parts.Core = v);
            Number(UNITS, "segments", Kind.Int, () => ship.WagonCount, v =>
            {
                int want = Math.Min(10, (int)v);
                if (want < ship.WagonCount) Tell("Segments can only be added.", false);
                for (int n = ship.WagonCount; n < want; n++) ship.AddWagon();
            }, HasShip);
            Entry room = Flag(UNITS, "no_module_limit");
            new Held<int>(() => HasShip() ? parts.Core : null, o => ((TrainCoreItemDefinition)o).SlotCount, (o, v) => ((TrainCoreItemDefinition)o).SlotCount = v, () => room.On, v => 100000);
            Button(UNITS, "install_upgrades", () =>
            {
                foreach (string n in extras)
                {
                    ItemDefinition i = Item(n);
                    if (i != null && !parts.IsInstalled(i)) parts.Add(null, i, PropertySetReader.EmptySet, 1, 0);
                }
            }, HasShip);

            Flag(UNITS, "instant_drones", () =>
            {
                if (ship == null) return;
                foreach (HelperDroneManufacturing m in ship.GetComponentsInChildren<HelperDroneManufacturing>())
                    if (m.IsManufacturing && m.Progress < 1f) m.SetProgress(1f);
            });

            Button(UNITS, "get_drillship", NewDrillship, NoShip);
        }
    }
}
