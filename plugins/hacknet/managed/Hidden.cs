// The game's members, found by name: nearly every class of the game is internal to it. Each one is
// listed here once, so check/ can compare the whole list with an installed game.
using System;
using System.Collections.Generic;
using System.Reflection;

namespace ParadoxHacknet
{
    // One field or method of the game.
    internal sealed class Member
    {
        internal readonly string Class, Name, Shape;   // Shape: a field's type, or a method's parameter count
        private FieldInfo field;
        private MethodInfo method;

        internal Member(string cls, string name, string shape)
        {
            Class = cls;
            Name = name;
            Shape = shape;
            Hidden.All.Add(this);
        }

        internal bool Find(Assembly game)
        {
            const BindingFlags any = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
            Type t = game.GetType("Hacknet." + Class);
            if (t == null) return false;
            if (!int.TryParse(Shape, out int count)) return (field = t.GetField(Name, any)) != null;
            foreach (MethodInfo m in t.GetMethods(any))
                if (m.Name == Name && m.GetParameters().Length == count) method = m;
            return method != null;
        }

        internal object Get(object o) => field.GetValue(o);
        internal T Get<T>(object o) => (T)field.GetValue(o);
        internal void Set(object o, object v) => field.SetValue(o, v);
        internal object Call(object o, params object[] with) => method.Invoke(o, with);
    }

    public static class Hidden
    {
        internal static readonly List<Member> All = new List<Member>();

        internal static readonly Member
            CurrentSession = new Member("OS", "currentInstance", "OS"),
            Subscriptions = new Member("OS", "UpdateSubscriptions", "Action`1"),
            Multiplayer = new Member("OS", "multiplayer", "Boolean"),
            Loaded = new Member("OS", "isLoaded", "Boolean"),
            Me = new Member("OS", "thisComputer", "Computer"),
            Connected = new Member("OS", "connectedComp", "Computer"),
            TotalRam = new Member("OS", "totalRam", "Int32"),
            Programs = new Member("OS", "exes", "List`1"),
            Trace = new Member("OS", "traceTracker", "TraceTracker"),
            Trackers = new Member("OS", "TrackersInProgress", "List`1"),
            Map = new Member("OS", "netMap", "NetworkMap"),
            Mission = new Member("OS", "currentMission", "ActiveMission"),
            OwnFaction = new Member("OS", "currentFaction", "Faction"),
            TakeAdmin = new Member("OS", "takeAdmin", "0"),
            Write = new Member("OS", "write", "1"),
            ProgramUpdate = new Member("ExeModule", "Update", "1"),
            TraceActive = new Member("TraceTracker", "active", "Boolean"),
            TraceTimer = new Member("TraceTracker", "timer", "Single"),
            TraceFreeze = new Member("TraceTracker", "timeSinceFreezeRequest", "Single"),
            Ip = new Member("Computer", "ip", "String"),
            AdminPassword = new Member("Computer", "adminPass", "String"),
            PortsOpen = new Member("Computer", "portsOpen", "List`1"),
            HasProxy = new Member("Computer", "proxyActive", "Boolean"),
            Wall = new Member("Computer", "firewall", "Firewall"),
            Files = new Member("Computer", "files", "FileSystem"),
            WallSolved = new Member("Firewall", "solved", "Boolean"),
            Root = new Member("FileSystem", "root", "Folder"),
            FolderFiles = new Member("Folder", "files", "List`1"),
            FindFolder = new Member("Folder", "searchForFolder", "1"),
            FileName = new Member("FileEntry", "name", "String"),
            FileData = new Member("FileEntry", "data", "String"),
            Nodes = new Member("NetworkMap", "nodes", "List`1"),
            VisibleNodes = new Member("NetworkMap", "visibleNodes", "List`1"),
            Goals = new Member("ActiveMission", "goals", "List`1"),
            FactionPoints = new Member("Faction", "playerValue", "Int32"),
            AddFactionPoints = new Member("Faction", "addValue", "2"),
            ToolNames = new Member("PortExploits", "cracks", "Dictionary`2"),
            ToolData = new Member("PortExploits", "crackExeData", "Dictionary`2");

        internal static Assembly Game
        {
            get
            {
                foreach (Assembly a in AppDomain.CurrentDomain.GetAssemblies())
                    if (a.GetName().Name == "Hacknet") return a;
                return null;
            }
        }

        public static bool AllFound
        {
            get
            {
                Assembly game = Game;
                foreach (Member m in All)
                    if (!m.Find(game)) return false;
                return true;
            }
        }

        // For the tests: every member of the game this helper uses.
        public static string Members()
        {
            var lines = new List<string>();
            foreach (Member m in All) lines.Add(m.Class + " " + m.Name + " " + m.Shape);
            return string.Join("\n", lines.ToArray());
        }

        // A new file, made by the game's own class.
        internal static object NewFile(string data, string name) =>
            Activator.CreateInstance(Game.GetType("Hacknet.FileEntry"), data, name);
    }
}
