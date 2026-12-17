// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/volcanoids/trainer.json.
using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.Networking;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, ITEMS = 2, UNITS = 3, WORLD = 4, GAME = 5;

        public static void Register()
        {
            RegisterPlayer();
            RegisterMoney();
            RegisterItems();
            RegisterCrafting();
            RegisterUnits();
            RegisterCogs();
            RegisterWorld();
            RegisterGame();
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

        private static Entry Choice(int list, string id, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Choice);
            e.When = when;
            return e;
        }

        // A multiplier of one value of the game: 1 leaves it alone.
        private static Entry Times<T>(int list, string id, Func<T> owner, Func<T, float> get, Action<T, float> set) where T : class
        {
            Entry e = Setting(list, id, 1);
            new Held<float>(owner, o => get((T)o), (o, v) => set((T)o, v), () => e.Value != 1, v => v * (float)e.Value);
            return e;
        }

        private static Entry Times(int list, string id, Func<DevSettings, float> get, Action<DevSettings, float> set) =>
            Times(list, id, Rules, get, set);

        // The game has switches of its own for testing; a toggle holds one of them.
        private static Entry Switch(int list, string id, Func<DevSettings, bool> get, Action<DevSettings, bool> set)
        {
            Entry e = Flag(list, id);
            new Held<bool>(Rules, o => get((DevSettings)o), (o, v) => set((DevSettings)o, v), () => e.On, v => true);
            return e;
        }

        private static DevSettings Rules() => DevSettings.Instance;

        // ------------------------------------------------------------ the game, looked up once a frame
        internal static GameObject Me { get; private set; }
        private static TrainCrew crew;
        private static TrainWagons ship;
        private static TrainUpgrades parts;
        private static TrainRuntime power;
        private static Inventory pack;
        private static Tool tool;

        internal static void Look()
        {
            GameObject me = Player.Local;
            Me = me != null ? me : null;
            crew = null;
            tool = null;
            if (Me == null)
            {
                pack = null;
                ship = null;
                parts = null;
                power = null;
                return;
            }
            if (pack == null || pack.gameObject != Me) pack = Me.GetComponent<Inventory>();
            var tools = Me.GetComponent<Tools>();
            if (tools != null && tools.ActiveTool != null) tool = tools.ActiveTool;
            var member = Me.GetComponent<TrainCrewMember>();
            TrainCrew mine = member != null ? member.PrimaryDrillship : null;
            if (mine != null) crew = mine;
            ship = crew != null ? crew.GetComponent<TrainWagons>() : null;
            parts = crew != null ? crew.GetComponent<TrainUpgrades>() : null;
            power = crew != null ? crew.GetComponent<TrainRuntime>() : null;
        }

        private static bool HasShip() => ship != null && parts != null && power != null;
        private static bool NoShip() => ship == null;

        private static Weapon Gun => tool as Weapon;

        internal static void Tell(string text, bool good = true)
        {
            if (Hidden.Notice == null) return;
            Hidden.Notice.Invoke(null, new object[] { "Paradox", text, new object[0], good ? 4f : 6f, null, 1f, HudNotification.DisplayCategory.Normal, 0f });
        }

        private static T[] Every<T>() where T : UnityEngine.Object => UnityEngine.Object.FindObjectsByType<T>(FindObjectsSortMode.None);

        // ------------------------------------------------------------ items
        private static readonly Dictionary<string, ItemDefinition> known = new Dictionary<string, ItemDefinition>();

        private static ItemDefinition Item(string name)
        {
            if (known.TryGetValue(name, out ItemDefinition d) && d != null) return d;
            known.Clear();
            foreach (ItemDefinition i in RuntimeAssetDatabase.Get<ItemDefinition>())
                if (i != null) known[i.name] = i;
            return known.TryGetValue(name, out d) ? d : null;
        }

        private static ItemDefinition Picked(string id)
        {
            uint h = Host.Find(id).Picked;
            if (h == 0)
            {
                Tell("Choose something first.", false);
                return null;
            }
            foreach (ItemDefinition i in RuntimeAssetDatabase.Get<ItemDefinition>())
                if (i != null && Host.Key32(i.name) == h) return i;
            Tell("That is not in this version of the game.", false);
            return null;
        }

        private static InventoryAggregate Cargo => crew != null ? crew.GetComponent<OnlineCargo>() : null;

        // A gun comes loaded, as a new one from the game does.
        private static PropertySetReader FreshStats(ItemDefinition item)
        {
            var gun = (item as ToolItemDefinition)?.Prefab as Weapon;
            var reloader = gun != null ? gun.Reloader as WeaponReloaderAmmo : null;
            if (reloader == null || reloader.Definition == null || reloader.Definition.Ammunition.Length == 0) return PropertySetReader.EmptySet;
            var s = new PropertySet(2);
            s.Set(RuntimeAssetCache<CommonStats>.Instance.LoadedAmmo, reloader.Definition.Ammunition[0]);
            s.Set(RuntimeAssetCache<CommonStats>.Instance.LoadedAmmoAmount, reloader.Definition.AmmoCapacity);
            return s;
        }

        private static int Give(ItemDefinition item, int count, bool shipFirst)
        {
            PropertySetReader stats = FreshStats(item);
            InventoryAggregate cargo = Cargo;
            int left = count;
            if (shipFirst && cargo != null) left -= cargo.Add(null, item, stats, left, 0);
            if (left > 0 && pack != null) left -= pack.Add(item, stats, left);
            if (left > 0 && !shipFirst && cargo != null) left -= cargo.Add(null, item, stats, left, 0);
            return count - left;
        }

        // ------------------------------------------------------------ places
        private static void MoveTo(Vector3 where)
        {
            Me.transform.position = where;
            var controller = Me.GetComponent<CharacterController>();
            if (controller != null)
            {
                controller.enabled = false;
                controller.enabled = true;
            }
            var actuator = Me.GetComponent<CharacterActuator>();
            if (actuator != null)
            {
                actuator.enabled = false;
                actuator.enabled = true;
            }
        }

        private static float Far(Component c) => (c.transform.position - Me.transform.position).sqrMagnitude;
    }
}
