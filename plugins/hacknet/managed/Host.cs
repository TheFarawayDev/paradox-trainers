// The in-game half of the Hacknet trainer. The native loader (../native/loader.cpp) starts it inside
// the game's .NET runtime and hands it the shared block (see "In-game helpers" in
// docs/platform/CHEAT_FILE.md). Paradox writes into the block from outside; everything here runs on the
// game's main thread, once an update, and changes the game only through the game's own classes, found by name
// because the game keeps nearly all of them to itself (Hidden.cs).
// Hacknet is a 32-bit process: every address in the block is written as 64 bits all the same.
using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace ParadoxHacknet
{
    internal enum Kind { Flag, Int, Float, Button, Choice }

    // One slot Paradox can see: 32 bytes { u64 key, 4-byte value, 4 free, 4-byte value last shown, 12 free }.
    internal sealed unsafe class Entry
    {
        public string Id;
        public int List;
        public Kind Kind;
        public byte* Slot;
        public Func<bool> When;        // null: whenever a session is open
        public Func<double> Get;       // numbers: the live value (null: the number is a setting kept here)
        public Action<double> Set;
        public Action Run;             // buttons: once; flags: about four times a second while on
        public Action Each;            // flags: every frame while on
        public double Default, Value;
        public bool On, Broken;
        public long LastSeen;

        private int* Val => (int*)(Slot + 8);
        private int* Shown => (int*)(Slot + 16);

        private static int Pack(Kind k, double v)
        {
            if (k != Kind.Float) return (int)Math.Max(int.MinValue, Math.Min(int.MaxValue, Math.Round(v)));
            float f = (float)v;
            return *(int*)&f;
        }

        private static double Unpack(Kind k, int v) => k == Kind.Float ? *(float*)&v : v;

        // Shows a value, unless Paradox wrote one since the last look.
        public void Publish(double v)
        {
            int shown = Volatile.Read(ref *Shown), next = Pack(Kind, v);
            if (shown == next) return;
            Volatile.Write(ref *Shown, next);
            if (Interlocked.CompareExchange(ref *Val, next, shown) != shown) Volatile.Write(ref *Shown, shown);
        }

        // True when Paradox wrote a new value.
        public bool Taken(out double v)
        {
            int now = Volatile.Read(ref *Val);
            v = Unpack(Kind, now);
            if (now == Volatile.Read(ref *Shown)) return false;
            Volatile.Write(ref *Shown, now);
            return !double.IsNaN(v) && !double.IsInfinity(v);
        }

        public bool TakePress() => Interlocked.Exchange(ref *Val, 0) != 0;

        public uint Picked => (uint)Volatile.Read(ref *Val);

        // A switched-on toggle writes 1 ten times a second. 0xFF marks one as seen, so a toggle ends by
        // itself soon after Paradox stops writing (switched off, closed or crashed).
        public bool PollFlag(long now)
        {
            byte* b = Slot + 8;
            byte v = Volatile.Read(ref *b);
            if (v != 0 && v != 0xFF)
            {
                LastSeen = now;
                Volatile.Write(ref *b, 0xFF);
            }
            else if (v == 0) LastSeen = 0;
            else if (now - LastSeen > 1500) Volatile.Write(ref *b, 0);
            return LastSeen != 0 && now - LastSeen <= 1500;
        }
    }

    public static unsafe class Host
    {
        private const int StateReady = 1, StateFailed = 2, StateOff = 3;
        private const int OffHeartbeat = 8, OffState = 16, OffMessage = 24, MessageSize = 168, OffLists = 192, ListCount = 6, MaxPerList = 512;

        private static byte* block;
        private static readonly List<Entry> entries = new List<Entry>();
        private static readonly Dictionary<string, Entry> byId = new Dictionary<string, Entry>();
        private static readonly List<Entry>[] visible = new List<Entry>[ListCount];
        private static long lastFast, lastSlow, lastNumbers;
        private static int booted;
        private static int tickIndex;

        public static bool Connected { get; private set; }
        public static bool Playing { get; private set; }

        // Called by the loader through the runtime's host, on the loader's thread, with the block's address
        // as text: 0 = running, 1 = the game is still starting, 2 = given up.
        public static int Start(string arg)
        {
            try
            {
                if (!ulong.TryParse(arg, out ulong at) || at == 0 || at > uint.MaxValue) return 2;
                block = (byte*)(uint)at;
                if (booted != 0) return 0;
                return GameLoaded() && Begin() ? 0 : 1;
            }
            catch (Exception e)
            {
                if (block != null) Fail(e);
                return 2;
            }
        }

        // The game is its own program file, loaded before anything else runs.
        private static bool GameLoaded()
        {
            foreach (var a in AppDomain.CurrentDomain.GetAssemblies())
                if (a.GetName().Name == "Hacknet") return true;
            return false;
        }

        // The game keeps a list of functions it calls once an update while a session is open (UpdateSubscriptions).
        // Each session has its own, so a thread of ours looks for a new one twice a second and joins it. That
        // thread touches nothing else of the game.
        private static bool Begin()
        {
            if (!Hidden.AllFound) throw new MissingMemberException("a member of the game is gone");
            if (Interlocked.Exchange(ref booted, 1) != 0) return true;
            Boot();
            new Thread(Join) { IsBackground = true, Name = "Paradox" }.Start();
            return true;
        }

        private static readonly Action<float> tick = Tick;
        private static readonly object gate = new object();
        private static long lastTick;

        private static void Join()
        {
            for (; ; Thread.Sleep(500)) Safely(JoinOnce, 4);
        }

        private static void JoinOnce()
        {
            object os = Hidden.CurrentSession.Get(null);
            if (os != null)
            {
                var now = (Action<float>)Hidden.Subscriptions.Get(os);
                if (now == null || Array.IndexOf(now.GetInvocationList(), tick) < 0) Hidden.Subscriptions.Set(os, now + tick);
            }
            // Back in the menu nothing calls the helper any more, so the lists are emptied from here.
            lock (gate)
            {
                if (Clock() - lastTick <= 1500 || !Playing) return;
                Playing = false;
                Rebuild(false);
            }
        }

        private static void Fail(Exception e)
        {
            Say(StateFailed, "This version of the game is not supported yet.");
            Log(e.ToString());
        }

        // A debugger sees these.
        internal static void Log(string text) => System.Diagnostics.Debug.WriteLine("[Paradox] " + text);

        private static void Boot()
        {
            for (int i = 0; i < ListCount; i++)
            {
                visible[i] = new List<Entry>();
                byte* h = block + OffLists + 16 * i;
                *(ulong*)h = Address(Zeroed(8 * MaxPerList));
                *(int*)(h + 8) = MaxPerList;
            }
            Cheats.Register();
            Say(StateReady, "");
        }

        private static float passed;   // seconds since the last update

        internal static float Passed => passed;

        private static void Tick(float seconds)
        {
            lock (gate)
            {
                lastTick = Clock();
                passed = seconds;
                Safely(FrameInner, 0);
            }
        }

        // An address as Paradox reads it: 64 bits, the upper half zero.
        private static ulong Address(void* p) => (ulong)(uint)p;

        private static byte* Zeroed(int bytes)
        {
            byte* p = (byte*)Marshal.AllocHGlobal(bytes);
            for (int i = 0; i < bytes; i++) p[i] = 0;
            return p;
        }

        private static int saidState = -1;
        private static string said;

        private static void Say(int state, string message)
        {
            if (state == saidState && message == said) return;
            byte[] text = Encoding.ASCII.GetBytes(message);
            int n = Math.Min(text.Length, MessageSize - 1);
            for (int i = 0; i < MessageSize; i++) block[OffMessage + i] = i < n ? text[i] : (byte)0;
            Volatile.Write(ref *(int*)(block + OffState), state);
            saidState = state;
            said = message;
        }

        // The key of an entry and of a choice: FNV-1a over its name.
        public static ulong Key(string s)
        {
            ulong h = 14695981039346656037UL;
            foreach (char c in s) h = (h ^ (byte)c) * 1099511628211UL;
            return h;
        }

        public static uint Key32(string s)
        {
            uint h = 2166136261U;
            foreach (char c in s) h = (h ^ (byte)c) * 16777619U;
            return h;
        }

        internal static Entry Add(int list, string id, Kind kind)
        {
            var e = new Entry { Id = id, List = list, Kind = kind, Slot = Zeroed(32) };
            *(ulong*)e.Slot = Key(id);
            byId.Add(id, e);
            entries.Add(e);
            return e;
        }

        internal static Entry Find(string id) => byId[id];

        internal static bool IsOn(string id) => byId[id].On;

        private static void Guard(Entry e, Action a)
        {
            try
            {
                a();
            }
            catch (Exception ex)
            {
                if (!e.Broken) Log(e.Id + " did not work: " + ex);
                e.Broken = true;
                if (e.Kind == Kind.Button) Cheats.Tell("That did not work in this version of the game.", false);
            }
        }

        [DllImport("kernel32.dll", EntryPoint = "GetTickCount64")]
        private static extern long Clock();

        private static readonly bool[] failed = new bool[5];

        // One part that fails must not take the rest with it.
        private static void Safely(Action a, int part)
        {
            try
            {
                a();
            }
            catch (Exception e)
            {
                if (failed[part]) return;
                failed[part] = true;
                Log(e.ToString());
            }
        }

        private static void FrameInner()
        {
            long now = Clock();
            bool connected = now - Volatile.Read(ref *(long*)(block + OffHeartbeat)) < 3000;
            if (connected || Connected) Safely(Cheats.Look, 1);
            bool playing = Cheats.InWorld;
            // A match against another player stays fair.
            if (Cheats.InMultiplayer)
            {
                playing = false;
                Say(StateOff, "Cheats are off in a multiplayer game.");
            }
            else Say(StateReady, "");
            if (Connected && !connected) ResetSettings();
            Connected = connected;
            Playing = playing;

            if (now - lastFast >= 50)
            {
                lastFast = now;
                foreach (Entry e in entries)
                {
                    if (e.Kind != Kind.Flag) continue;
                    bool on = e.PollFlag(now) && connected && playing;
                    if (on == e.On) continue;
                    e.On = on;
                    e.Broken = false;
                }
                Safely(Keep.Refresh, 2);
            }
            if (!connected) return;

            foreach (Entry e in entries)
            {
                if (e.Kind == Kind.Button)
                {
                    if (e.TakePress() && playing && Shown(e)) Guard(e, e.Run);
                }
                else if (e.Kind == Kind.Int || e.Kind == Kind.Float)
                {
                    if (!e.Taken(out double v)) continue;
                    if (e.Get == null) e.Value = v;
                    if (e.Set != null && playing && Shown(e)) Guard(e, () => e.Set(v));
                    if (e.Get == null) Safely(Keep.Refresh, 2);
                }
            }
            if (playing)
                foreach (Entry e in entries)
                    if (e.Kind == Kind.Flag && e.On && e.Each != null) Guard(e, e.Each);
            if (playing) Safely(Cheats.EveryUpdate, 3);
            if (now - lastSlow >= 250)
            {
                lastSlow = now;
                tickIndex++;
                if (playing)
                    foreach (Entry e in entries)
                        if (e.Kind == Kind.Flag && e.On && e.Run != null) Guard(e, e.Run);
            }
            if (now - lastNumbers >= 400)
            {
                lastNumbers = now;
                foreach (Entry e in entries)
                {
                    if (e.Kind != Kind.Int && e.Kind != Kind.Float) continue;
                    if (e.Get == null) e.Publish(e.Value);
                    else if (playing && Shown(e)) Guard(e, () => e.Publish(e.Get()));
                }
                Rebuild(playing);
            }
        }

        // Every how many quarter seconds a slow job runs.
        internal static bool Every(int quarters) => tickIndex % quarters == 0;

        private static void ResetSettings()
        {
            foreach (Entry e in entries)
            {
                if (e.Get != null || e.Kind != Kind.Int && e.Kind != Kind.Float) continue;
                e.Value = e.Default;
                e.Publish(e.Default);
            }
            Safely(Keep.Refresh, 2);
        }

        private static bool Shown(Entry e)
        {
            if (e.When == null) return true;
            try
            {
                return e.When();
            }
            catch (Exception)
            {
                return false;
            }
        }

        // The lists hold only what can be used right now; Paradox shows the rest as "not in the game right now".
        private static void Rebuild(bool playing)
        {
            for (int i = 0; i < ListCount; i++)
            {
                int n = 0;
                bool same = true;
                List<Entry> list = visible[i];
                if (playing)
                    foreach (Entry e in entries)
                    {
                        if (e.List != i || !Shown(e)) continue;
                        if (n >= list.Count || list[n] != e)
                        {
                            same = false;
                            if (n < list.Count) list[n] = e; else list.Add(e);
                        }
                        n++;
                    }
                if (same && n == list.Count) continue;
                if (n < list.Count) list.RemoveRange(n, list.Count - n);
                byte* h = block + OffLists + 16 * i;
                long* data = (long*)(uint)*(ulong*)h;
                for (int k = 0; k < n; k++) Volatile.Write(ref data[k], (long)Address(list[k].Slot));
                Volatile.Write(ref *(int*)(h + 12), n);
            }
        }

        // For the tests: every id this helper knows.
        public static string Ids()
        {
            var sb = new StringBuilder();
            foreach (Entry e in entries) sb.Append(e.List).Append(' ').Append(e.Kind).Append(' ').Append(e.Id).Append('\n');
            return sb.ToString();
        }
    }
}
