// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/terraria/trainer.json.
using System;
using System.Collections.Generic;
using System.Reflection;
using Terraria;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, ITEMS = 2, UNITS = 3, WORLD = 4, GAME = 5;

        // Nothing of the game is touched while registering: the tests run it without the game.
        public static void Register()
        {
            RegisterPlayer();
            RegisterMoney();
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

        // A value that is not part of any one object of the game, such as the time of day.
        private static readonly object World = new object();

        // ------------------------------------------------------------ the game, looked up once an update
        internal static bool InWorld { get; private set; }
        internal static bool InMultiplayer { get; private set; }
        private static Player me;

        internal static void Look()
        {
            me = null;
            InMultiplayer = false;
            InWorld = !Main.gameMenu && Main.player != null;
            if (!InWorld) return;
            InMultiplayer = Main.netMode != 0;
            Player p = Main.player[Main.myPlayer];
            if (p != null && p.active) me = p;
            else InWorld = false;
        }

        private static Player Me => me;
        private static bool Alive() => me != null && !me.dead;
        private static bool HasHeld() => me != null && me.HeldItem != null && me.HeldItem.type > 0;

        internal static void Tell(string text, bool good = true)
        {
            if (good) Main.NewText(text, 120, 190, 255);
            else Main.NewText(text, 255, 170, 120);
        }

        // ------------------------------------------------------------ the game's ids
        // The option of a list is the 32-bit key of the name the game gives the thing in its id
        // tables (Terraria.ID.ItemID and the like), read from the game itself.
        private static readonly Dictionary<string, Dictionary<uint, int>> keys = new Dictionary<string, Dictionary<uint, int>>();
        private static readonly Dictionary<string, Dictionary<string, int>> names = new Dictionary<string, Dictionary<string, int>>();

        private static void Load(string table)
        {
            if (keys.ContainsKey(table)) return;
            var byKey = new Dictionary<uint, int>();
            var byName = new Dictionary<string, int>();
            Type t = typeof(Main).Assembly.GetType("Terraria.ID." + table);
            if (t != null)
                foreach (FieldInfo f in t.GetFields(BindingFlags.Public | BindingFlags.Static))
                {
                    if (!f.IsLiteral || f.FieldType != typeof(short) && f.FieldType != typeof(int) && f.FieldType != typeof(ushort)) continue;
                    int v = Convert.ToInt32(f.GetRawConstantValue());
                    byKey[Host.Key32(f.Name)] = v;
                    byName[f.Name] = v;
                }
            keys[table] = byKey;
            names[table] = byName;
        }

        // The id of a name in the game's tables, or -1.
        internal static int Id(string table, string name)
        {
            Load(table);
            return names[table].TryGetValue(name, out int v) ? v : -1;
        }

        private static int Picked(string id, string table)
        {
            uint h = Host.Find(id).Picked;
            if (h == 0)
            {
                Tell("Choose something first.", false);
                return -1;
            }
            Load(table);
            if (keys[table].TryGetValue(h, out int v)) return v;
            Tell("That is not in this version of the game.", false);
            return -1;
        }

        // The option of a list made here: the 32-bit key of its own name.
        private static int PickedOf(string id, params string[] options)
        {
            uint h = Host.Find(id).Picked;
            for (int i = 0; i < options.Length; i++)
                if (Host.Key32(options[i]) == h) return i;
            Tell("Choose something first.", false);
            return -1;
        }
    }
}
