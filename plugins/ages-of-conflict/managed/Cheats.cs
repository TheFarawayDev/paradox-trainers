// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/ages-of-conflict/trainer.json.
using System;
using System.Collections.Generic;

namespace ParadoxAgesOfConflict
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, MONEY = 1, UNITS = 3, WORLD = 4, GAME = 5;

        public static void Register()
        {
            RegisterNation();
            RegisterMoney();
            RegisterArmy();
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

        // ------------------------------------------------------------ the game, looked up once a frame
        internal static bool InWorld { get; private set; }

        // The nation that is selected on the map, and the one the toggles look after: the last one that
        // "Make This My Nation" was pressed for, or else the first one selected on this map.
        private static Nation selected, mine;

        internal static void Look()
        {
            Session s = Session.Instance;
            InWorld = s != null && s.activeStateOn && Events.activeNations != null && MySingleton<Events>.Instance != null;
            selected = null;
            if (!InWorld)
            {
                mine = null;
                return;
            }
            Nation n = s.selectedNation;
            if (n != null && !n.destroyed) selected = n;
            if (mine != null && (mine.destroyed || !Events.activeNations.Contains(mine))) mine = null;
            if (mine == null) mine = selected;
        }

        private static bool HasSelected() => selected != null;
        private static bool HasMine() => mine != null;
        private static bool HasOther() => mine != null && selected != null && selected != mine;

        private static List<Nation> Others()
        {
            var all = new List<Nation>();
            foreach (Nation n in Events.activeNations)
                if (n != null && !n.destroyed && n != mine) all.Add(n);
            return all;
        }

        internal static void Tell(string text, bool good = true) => UnityEngine.Debug.Log("[Paradox] " + text);
    }
}
