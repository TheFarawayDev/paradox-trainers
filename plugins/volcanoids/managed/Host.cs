// The in-game half of the Volcanoids trainer. The native loader (../native/loader.cpp) starts it inside
// the game and hands it the shared block (see "In-game helpers" in docs/platform/CHEAT_FILE.md).
// Paradox writes into the block from outside; everything here runs on the game's main thread, once a
// frame, and changes the game only through the game's own classes.
using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using UnityEngine;
using UnityEngine.Networking;

namespace ParadoxVolcanoids
{
    internal enum Kind { Flag, Int, Float, Button, Choice }

    // One slot Paradox can see: 32 bytes { u64 key, 4-byte value, 4 free, 4-byte value last shown, 12 free }.
    internal sealed unsafe class Entry
    {
        public string Id;
        public int List;
        public Kind Kind;
        public byte* Slot;
        public Func<bool> When;        // null: whenever a world is loaded
        public Func<double> Get;       // numbers: the live value (null: the number is a setting kept here)
        public Action<double> Set;
        public Action Run;             // buttons: once; flags: about four times a second while on
        public Action Each;            // flags: every frame while on
        public Action<bool> Switched;  // flags: turned on or off
        public double Default, Value;
        public bool On, Broken;
        public long LastSeen;

        private int* Val => (int*)(Slot + 8);
        private int* Shown => (int*)(Slot + 16);

        private static int Pack(Kind k, double v) =>
            k == Kind.Float ? BitConverter.SingleToInt32Bits((float)v) : (int)Math.Max(int.MinValue, Math.Min(int.MaxValue, Math.Round(v)));

        private static double Unpack(Kind k, int v) => k == Kind.Float ? BitConverter.Int32BitsToSingle(v) : v;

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
        private const int StateStarting = 0, StateReady = 1, StateFailed = 2, StateBlocked = 3;
        private const int OffHeartbeat = 8, OffState = 16, OffMessage = 24, MessageSize = 168, OffLists = 192, ListCount = 6, MaxPerList = 512;

        private static byte* block;
        private static readonly List<Entry> entries = new List<Entry>();
        private static readonly Dictionary<string, Entry> byId = new Dictionary<string, Entry>();
        private static readonly List<Entry>[] visible = new List<Entry>[ListCount];
        private static long lastFast, lastSlow, lastNumbers;
        private static int booted;
        private static int tickIndex;
        private static SynchronizationContext unity;
        private static SendOrPostCallback again;

        public static bool Connected { get; private set; }
        public static bool Playing { get; private set; }

        // Called by the loader on its own thread: 0 = running, 1 = the game is still starting.
        public static int Start(IntPtr arg, int size)
        {
            try
            {
                if (arg == IntPtr.Zero) return 2;
                block = (byte*)arg;
                if (booted != 0) return 0;
                return GameLoaded() && Begin() ? 0 : 1;
            }
            catch (Exception e)
            {
                if (block != null) Fail(e);
                return 2;
            }
        }

        // Nothing of the game may be touched before its own code is loaded: Mono remembers a missing assembly.
        private static bool GameLoaded()
        {
            bool unity = false, game = false;
            foreach (var a in AppDomain.CurrentDomain.GetAssemblies())
            {
                string name = a.GetName().Name;
                unity |= name == "UnityEngine.CoreModule";
                game |= name == "Volcanoids";
            }
            return unity && game;
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static bool Begin()
        {
            if (Interlocked.Exchange(ref booted, 1) != 0) return true;
            try
            {
                // Unity's own way from another thread to its main one.
                Awaitable.MainThreadAsync().GetAwaiter().OnCompleted(Boot);
            }
            catch (NullReferenceException)
            {
                booted = 0;   // Unity has not set it up yet
                return false;
            }
            return true;
        }

        private static void Fail(Exception e)
        {
            Say(StateFailed, "This version of the game is not supported yet.");
            try
            {
                LogIt(e);
            }
            catch (Exception)
            {
                // not even the game's log is where it was
            }
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void LogIt(Exception e) => Debug.LogWarning("[Paradox] " + e);

        private static void Boot()
        {
            try
            {
                for (int i = 0; i < ListCount; i++)
                {
                    visible[i] = new List<Entry>();
                    byte* h = block + OffLists + 16 * i;
                    *(long*)h = (long)Zeroed(8 * MaxPerList);
                    *(int*)(h + 8) = MaxPerList;
                }
                Cheats.Register();
                unity = SynchronizationContext.Current;
                if (unity == null) throw new InvalidOperationException("no way back to the main thread");
                again = Frame;
                Say(StateReady, "");
                unity.Post(again, null);
            }
            catch (Exception e)
            {
                Fail(e);
            }
        }

        private static IntPtr Zeroed(int bytes)
        {
            IntPtr p = Marshal.AllocHGlobal(bytes);
            new Span<byte>((void*)p, bytes).Clear();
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
            var e = new Entry { Id = id, List = list, Kind = kind, Slot = (byte*)Zeroed(32) };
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
                if (!e.Broken) Debug.LogWarning("[Paradox] " + e.Id + " did not work: " + ex);
                e.Broken = true;
                if (e.Kind == Kind.Button) Cheats.Tell("That did not work in this version of the game.", false);
            }
        }

        [DllImport("kernel32.dll", EntryPoint = "GetTickCount64")]
        private static extern long Clock();

        // What is posted while Unity works through its queue runs in the next frame.
        private static void Frame(object nothing)
        {
            unity.Post(again, null);
            Safely(FrameInner, 0);
        }

        private static readonly bool[] failed = new bool[4];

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
                Debug.LogError("[Paradox] " + e);
            }
        }

        private static void FrameInner()
        {
            long now = Clock();
            bool connected = now - Volatile.Read(ref *(long*)(block + OffHeartbeat)) < 3000;
            if (connected || Connected) Safely(Cheats.Look, 1);
            bool guest = Cheats.Me != null && !NetworkServer.active;
            Say(guest ? StateBlocked : StateReady, guest ? "Cheats only work for the host of a co-op game." : "");
            bool playing = !guest && Cheats.Me != null;
            if (Connected && !connected || Playing && guest) ResetSettings();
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
                    if (e.Switched != null) Guard(e, () => e.Switched(on));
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
                long* data = (long*)*(long*)h;
                for (int k = 0; k < n; k++) Volatile.Write(ref data[k], (long)list[k].Slot);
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
