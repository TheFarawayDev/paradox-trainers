// What the cheats do. The ids are the names of the values in games/railroader/trainer.json.
using System;
using System.Collections.Generic;
using Game.Progression;
using Game.Reputation;
using Game.State;
using Model;
using Model.Definition;
using Model.Definition.Data;
using Model.Ops;
using Network;

namespace ParadoxRailroader
{
    internal static class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, UNITS = 3, WORLD = 4, GAME = 5;

        private const float Mph = 0.44703928f;   // in the game's meters per second

        public static void Register()
        {
            RegisterPlayer();
            RegisterMoney();
            RegisterTrains();
            RegisterWorld();
        }

        // ------------------------------------------------------------ registering
        private static Entry Flag(int list, string id, Action run = null, Action each = null, Action<bool> switched = null)
        {
            Entry e = Host.Add(list, id, Kind.Flag);
            e.Run = run;
            e.Each = each;
            e.Switched = switched;
            return e;
        }

        private static Entry Button(int list, string id, Action run, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Button);
            e.Run = run;
            e.When = when;
            return e;
        }

        private static Entry Number(int list, string id, Kind kind, Func<double> get, Action<double> set, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, kind);
            e.Get = get;
            e.Set = set;
            e.When = when;
            return e;
        }

        // A number kept here, not in the save. It goes back to its default when Paradox closes.
        private static Entry Setting(int list, string id, double value, Kind kind = Kind.Float)
        {
            Entry e = Host.Add(list, id, kind);
            e.Default = e.Value = value;
            e.Publish(value);
            return e;
        }

        // A multiplier of one value of the game: 1 leaves it alone.
        private static Entry Times(int list, string id, Func<object> owner, Func<object, float> get, Action<object, float> set)
        {
            Entry e = Setting(list, id, 1);
            new Held<float>(owner, get, set, () => e.Value != 1, v => v * (float)e.Value);
            return e;
        }

        // ------------------------------------------------------------ the game, looked up once a frame
        internal static bool InWorld { get; private set; }

        // Other players would see trains and money change without a reason.
        internal static bool Online { get; private set; }

        private static StateManager state;
        private static TrainController trains;

        internal static void Look()
        {
            bool running = Multiplayer.IsClientActive;
            Online = running && Multiplayer.Mode != ConnectionMode.Singleplayer;
            state = running ? StateManager.Shared : null;
            trains = running ? TrainController.Shared : null;
            InWorld = state != null && state.Storage != null && trains != null && Multiplayer.IsHost;
            if (!InWorld) lastBalance = null;
        }

        internal static void Tell(string text, bool good = true) => UnityEngine.Debug.Log("[Paradox] " + text);

        // ------------------------------------------------------------ you
        private static void RegisterPlayer()
        {
            Times(PLAYER, "walk_speed", Me, o => ((Character.CharacterController)o).maxStableMoveSpeed, (o, v) => ((Character.CharacterController)o).maxStableMoveSpeed = v);
            Times(PLAYER, "run_speed", Me, o => ((Character.CharacterController)o).runMoveSpeed, (o, v) => ((Character.CharacterController)o).runMoveSpeed = v);
            Times(PLAYER, "jump_strength", Me, o => ((Character.CharacterController)o).jumpUpSpeed, (o, v) => ((Character.CharacterController)o).jumpUpSpeed = v);
        }

        private static object Me()
        {
            CameraSelector c = CameraSelector.shared;
            return c != null && c.character != null ? c.character.character : null;
        }

        // ------------------------------------------------------------ money
        private static int? lastBalance;

        private static void RegisterMoney()
        {
            Number(MONEY, "money", Kind.Int, () => state.GetBalance(), v => Pay((int)v - state.GetBalance()));
            Button(MONEY, "add_money", () => Pay(10000));
            Flag(MONEY, "unlimited_money", each: () =>
            {
                int now = state.GetBalance();
                if (lastBalance is int before && now < before) Pay(before - now);
                lastBalance = state.GetBalance();
            }, switched: on => lastBalance = null);
            Number(MONEY, "loan", Kind.Int, () => state.Storage.LoanAmount, v => state.Storage.LoanAmount = (int)v);
            Flag(MONEY, "free_engineers", run: () =>
            {
                if (state.Storage.UnbilledAutoEngineerRunDuration > 0) state.Storage.UnbilledAutoEngineerRunDuration = 0;
            });
            Number(MONEY, "reputation", Kind.Int, () => Math.Round(ReputationTracker.Shared.Reputation * 100), v => Hidden.SetReputation(ReputationTracker.Shared, (float)v / 100), HasReputation);
            Flag(MONEY, "best_reputation", run: () =>
            {
                if (HasReputation() && ReputationTracker.Shared.Reputation < 1) Hidden.SetReputation(ReputationTracker.Shared, 1);
            });
        }

        private static bool HasReputation() => ReputationTracker.Shared != null;

        private static void Pay(int amount)
        {
            if (amount != 0) state.ApplyToBalance(amount, Ledger.Category.Bank, null, "Paradox", 0, true);
            lastBalance = null;
        }

        // ------------------------------------------------------------ trains
        private static void RegisterTrains()
        {
            Flag(UNITS, "unlimited_fuel", run: () =>
            {
                foreach (Car c in All()) Fill(c, 0.5f);
            });
            Button(UNITS, "fill_fuel", () =>
            {
                foreach (Car c in Selected()) Fill(c, 1);
            }, HasSelected);
            Button(UNITS, "repair_selected", () =>
            {
                foreach (Car c in Selected()) Repair(c);
            }, HasSelected);
            Button(UNITS, "repair_all", () =>
            {
                foreach (Car c in All()) Repair(c);
            });
            Entry wear = Flag(UNITS, "no_wear");
            new Held<float>(() => state, o => Car.WearMultiplier, (o, v) => Car.WearMultiplier = v, () => wear.On, v => 0);
            Entry oil = Flag(UNITS, "no_oiling", switched: on =>
            {
                if (!on) return;
                foreach (Car c in All()) Oil(c);
            });
            new Held<float>(() => state, o => Car.OilUseMultiplier, (o, v) => Car.OilUseMultiplier = v, () => oil.On, v => 0);
            Flag(UNITS, "no_derailing", each: () =>
            {
                foreach (Car c in trains.Cars)
                    if (c != null && c.IsDerailed) c.ApplyDerailmentDelta(-1);
            });
            Button(UNITS, "rerail_selected", () =>
            {
                foreach (Car c in Selected())
                    if (c.IsDerailed) c.ApplyDerailmentDelta(-1);
            }, HasSelected);
            Number(UNITS, "train_speed", Kind.Int, () => Math.Round(trains.SelectedCar.VelocityMphAbs), v => Go((float)v), HasSelected);
            Button(UNITS, "stop_train", () => Go(0), HasSelected);
            Times(UNITS, "engine_power", () => state, o => Car.TractiveForceMultiplier, (o, v) => Car.TractiveForceMultiplier = v);
            Times(UNITS, "brake_power", () => state, o => Car.BrakeForceMultiplier, (o, v) => Car.BrakeForceMultiplier = v);
        }

        private static bool HasSelected() => trains.SelectedCar != null;

        private static List<Car> Selected() => new List<Car>(trains.SelectedCar.EnumerateCoupled());

        private static List<Car> All()
        {
            var all = new List<Car>();
            foreach (Car c in trains.Cars)
                if (c != null) all.Add(c);
            return all;
        }

        // Coal, water and diesel: what a tender or an engine has to carry. Freight is left alone.
        private static void Fill(Car c, float below)
        {
            List<LoadSlot> slots = c.Definition.LoadSlots;
            for (int i = 0; i < slots.Count; i++)
            {
                string what = slots[i].RequiredLoadIdentifier;
                if (what != "coal" && what != "water" && what != "diesel-fuel" || c.Archetype == CarArchetype.HopperOpen) continue;
                float now = c.GetLoadInfo(i) is CarLoadInfo load ? load.Quantity : 0, most = slots[i].MaximumCapacity;
                if (now < most * below || below == 1) c.SetLoadInfo(i, new CarLoadInfo(what, most));
            }
        }

        private static void Repair(Car c)
        {
            if (c.Condition < 1) c.SetCondition(1);
            Oil(c);
        }

        private static void Oil(Car c)
        {
            if (c.NeedsOiling) c.OffsetOiled(1);
            if (c.HasHotbox) c.ControlProperties[Game.Messages.PropertyChange.Control.Hotbox] = KeyValue.Runtime.Value.Null();
        }

        private static void Go(float mph)
        {
            Car c = trains.SelectedCar;
            c.set.SetVelocity(mph * Mph * c.Orientation, Selected());
            c.ResetAtRest();
        }

        // ------------------------------------------------------------ the railroad
        private static void RegisterWorld()
        {
            Button(WORLD, "next_milestone", () => Progression.Shared.Advance(), () => Progression.Shared != null);
            Button(WORLD, "best_contracts", () =>
            {
                foreach (Industry i in OpsController.Shared.AllIndustries)
                    if (i.usesContract && !i.ProgressionDisabled && (i.Contract?.Tier ?? 0) < 5) i.SetContract(new Contract(5));
            }, () => OpsController.Shared != null);
            Button(WORLD, "clear_weather", () => StateManager.ApplyLocal(new Game.Messages.PropertyChange("_game", "weatherId", new Game.Messages.IntPropertyValue(0))));
            Button(WORLD, "skip_hour", () => StateManager.ApplyLocal(new Game.Messages.WaitTime { Hours = 1 }));
            Number(GAME, "clock_speed", Kind.Float, () => state.Storage.TimeMultiplier, v => state.Storage.TimeMultiplier = (float)v);
            Entry speed = Setting(GAME, "game_speed", 1);
            new Held<float>(() => state, o => 1, (o, v) =>
            {
                if (UnityEngine.Time.timeScale != 0) UnityEngine.Time.timeScale = v;   // the pause menu stops time
            }, () => speed.Value != 1, v => (float)speed.Value);
        }
    }
}
