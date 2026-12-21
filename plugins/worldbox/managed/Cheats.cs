// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/worldbox/trainer.json.
using System;
using System.Collections.Generic;

namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, ITEMS = 2, UNITS = 3, WORLD = 4, GAME = 5;

        public static void Register()
        {
            RegisterCreature();
            RegisterCity();
            RegisterItems();
            RegisterUnits();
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

        // The game has switches of its own for testing; a toggle holds one of them on.
        private static readonly object Game = new object();

        private static Entry Switch(int list, string id, DebugOption option)
        {
            Entry e = Flag(list, id);
            Hold(e, option);
            return e;
        }

        private static void Hold(Entry e, DebugOption option) =>
            new Held<bool>(() => Game, o => DebugConfig.isOn(option), (o, v) => DebugConfig.setOption(option, v, false), () => e.On, v => true);

        // ------------------------------------------------------------ the game, looked up once a frame
        internal static bool InWorld { get; private set; }
        private static Actor unit;
        private static City city;

        internal static void Look()
        {
            InWorld = Config.game_loaded && !Config.worldLoading && World.world != null && World.world.units != null && Hidden.Stats(World.world) != null;
            unit = null;
            city = null;
            if (!InWorld) return;
            Actor u = SelectedUnit.isSet() ? SelectedUnit.unit : null;
            if (u != null && u.isAlive()) unit = u;
            City c = unit != null ? unit.city : null;
            if (c == null || !c.isAlive()) c = SelectedMetas.selected_city;
            if (c != null && c.isAlive()) city = c;
        }

        private static bool HasUnit() => unit != null;
        private static bool HasCity() => city != null;

        // Every creature that is selected and alive; most cheats act on all of them.
        private static List<Actor> Selected()
        {
            var all = new List<Actor>();
            if (unit == null) return all;
            foreach (Actor a in SelectedUnit.getAllSelectedList())
                if (a != null && a.isAlive()) all.Add(a);
            if (all.Count == 0) all.Add(unit);
            return all;
        }

        private static List<Actor> Everyone()
        {
            var all = new List<Actor>();
            foreach (Actor a in World.world.units.getSimpleList())
                if (a != null && a.isAlive()) all.Add(a);
            return all;
        }

        internal static void Tell(string text, bool good = true) => WorldTip.showNow(text, false, "top", good ? 3f : 4f);

        // The option of a list is the 32-bit key of the id the game knows the thing by.
        private static T Picked<T>(string id, List<T> list) where T : Asset
        {
            uint h = Host.Find(id).Picked;
            if (h == 0)
            {
                Tell("Choose something first.", false);
                return null;
            }
            foreach (T a in list)
                if (a != null && Host.Key32(a.id) == h) return a;
            Tell("That is not in this version of the game.", false);
            return null;
        }
    }
}
