// What the cheats do. The ids are the names of the values in games/hacknet/trainer.json.
using System;
using System.Collections;
using System.Collections.Generic;

namespace ParadoxHacknet
{
    internal static class Cheats
    {
        private const int PLAYER = 0, ITEMS = 2, WORLD = 4, GAME = 5;

        // ------------------------------------------------------------ registering
        private static Entry Flag(int list, string id, Action run = null, Action each = null)
        {
            Entry e = Host.Add(list, id, Kind.Flag);
            e.Run = run;
            e.Each = each;
            return e;
        }

        private static void Button(int list, string id, Action run, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Button);
            e.Run = run;
            e.When = when;
        }

        private static void Number(int list, string id, Kind kind, Func<double> get, Action<double> set, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, kind);
            e.Get = get;
            e.Set = set;
            e.When = when;
        }

        // A number kept here, not in the save. It goes back to its default when Paradox closes.
        private static Entry Setting(int list, string id, double value, Kind kind)
        {
            Entry e = Host.Add(list, id, kind);
            e.Default = e.Value = value;
            e.Publish(value);
            return e;
        }

        // ------------------------------------------------------------ the game, looked up once an update
        internal static bool InWorld { get; private set; }
        internal static bool InMultiplayer { get; private set; }
        private static object os, me, there, trace;

        internal static void Look()
        {
            os = Hidden.CurrentSession.Get(null);
            me = os == null ? null : Hidden.Me.Get(os);
            there = os == null ? null : Hidden.Connected.Get(os);
            trace = os == null ? null : Hidden.Trace.Get(os);
            InMultiplayer = os != null && Hidden.Multiplayer.Get<bool>(os);
            InWorld = me != null && trace != null && Hidden.Loaded.Get<bool>(os);
        }

        internal static void Tell(string text, bool good = true) => Hidden.Write.Call(os, text);

        private static bool Connected() => there != null;
        private static bool Traced() => Hidden.TraceActive.Get<bool>(trace);

        // ------------------------------------------------------------ what each one does
        public static void Register()
        {
            // The game's own way to hold a trace: whoever asks within a fifth of a second keeps it still.
            Flag(PLAYER, "no_trace", each: () =>
            {
                Hidden.TraceFreeze.Set(trace, 0f);
                IList trackers = Hidden.Trackers.Get<IList>(os);
                if (trackers.Count > 0) trackers.Clear();
            });
            Number(PLAYER, "trace_time", Kind.Float, () => Hidden.TraceTimer.Get<float>(trace), v => Hidden.TraceTimer.Set(trace, (float)v), Traced);
            Button(PLAYER, "open_ports", () =>
            {
                IList open = Hidden.PortsOpen.Get<IList>(there);
                for (int i = 0; i < open.Count; i++) open[i] = (byte)1;
                Hidden.HasProxy.Set(there, false);
                object wall = Hidden.Wall.Get(there);
                if (wall != null) Hidden.WallSolved.Set(wall, true);
            }, Connected);
            Button(PLAYER, "take_admin", () => Hidden.TakeAdmin.Call(os), Connected);
            Button(PLAYER, "show_password", () => Tell("Admin password: " + Hidden.AdminPassword.Get(there)), Connected);
            Flag(PLAYER, "no_logs", run: () =>
            {
                if (there == null || there == me) return;
                string ip = Hidden.Ip.Get<string>(me);
                IList logs = Files(there, "log");
                if (logs == null) return;
                for (int i = logs.Count - 1; i >= 0; i--)
                    if ((Hidden.FileName.Get<string>(logs[i]) + Hidden.FileData.Get<string>(logs[i])).Contains(ip)) logs.RemoveAt(i);
            });

            Entry ram = Flag(ITEMS, "unlimited_ram");
            new Held<int>(() => os, o => Hidden.TotalRam.Get<int>(o), (o, v) => Hidden.TotalRam.Set(o, v), () => ram.On, v => Math.Max(v, 5000));
            Entry speed = Setting(ITEMS, "program_speed", 1, Kind.Int);
            speedOf = speed;
            Button(ITEMS, "all_programs", AddPrograms);

            Button(WORLD, "show_all", () =>
            {
                object map = Hidden.Map.Get(os);
                IList seen = Hidden.VisibleNodes.Get<IList>(map);
                int count = Hidden.Nodes.Get<IList>(map).Count;
                for (int i = 0; i < count; i++)
                    if (!seen.Contains(i)) seen.Add(i);
            });

            Button(GAME, "finish_goals", () => Hidden.Goals.Get<IList>(Hidden.Mission.Get(os)).Clear(), () => Hidden.Mission.Get(os) != null);
            Number(GAME, "faction_points", Kind.Int, () => Hidden.FactionPoints.Get<int>(Hidden.OwnFaction.Get(os)), v =>
            {
                object f = Hidden.OwnFaction.Get(os);
                Hidden.AddFactionPoints.Call(f, (int)v - Hidden.FactionPoints.Get<int>(f), os);
            }, () => Hidden.OwnFaction.Get(os) != null);
        }

        // ------------------------------------------------------------ programs
        private static Entry speedOf;

        // Programs get the same update a few times over, so each one does its work that much sooner.
        internal static void EveryUpdate()
        {
            int times = (int)Math.Min(50, speedOf.Value);
            if (times < 2) return;
            foreach (object program in new ArrayList(Hidden.Programs.Get<IList>(os)))
                for (int i = 1; i < times; i++) Hidden.ProgramUpdate.Call(program, Host.Passed);
        }

        private static IList Files(object computer, string folder)
        {
            object f = Hidden.FindFolder.Call(Hidden.Root.Get(Hidden.Files.Get(computer)), folder);
            return f == null ? null : Hidden.FolderFiles.Get<IList>(f);
        }

        private static void AddPrograms()
        {
            IList bin = Files(me, "bin");
            var have = new HashSet<string>();
            foreach (object f in bin) have.Add(Hidden.FileData.Get<string>(f));
            var data = Hidden.ToolData.Get<Dictionary<int, string>>(null);
            foreach (KeyValuePair<int, string> tool in Hidden.ToolNames.Get<Dictionary<int, string>>(null))
                if (tool.Key != 1 && data.TryGetValue(tool.Key, out string code) && have.Add(code))   // 1 is the tutorial
                    bin.Add(Hidden.NewFile(code, tool.Value));
        }
    }
}
