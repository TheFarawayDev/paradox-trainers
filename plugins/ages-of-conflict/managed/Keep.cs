// Values of the game that a cheat holds at something else for a while. Each one is put back when its
// cheat ends, when Paradox goes away, and when the game moves on to another object.
using System;
using System.Collections.Generic;
using System.Linq;

namespace ParadoxAgesOfConflict
{
    internal abstract class Keep
    {
        private static readonly List<Keep> all = new List<Keep>();

        protected Keep() => all.Add(this);

        protected abstract void Apply();
        protected abstract void Undo();

        // Objects of the game can be gone while something still points at them.
        protected static bool Alive(object o) => o is UnityEngine.Object u ? u != null : o != null;

        // About twenty times a second. One that fails ends alone.
        public static void Refresh()
        {
            foreach (Keep k in all)
            {
                try
                {
                    if (Host.Playing && Host.Connected) k.Apply();
                    else k.Undo();
                }
                catch (Exception e)
                {
                    if (!k.told) UnityEngine.Debug.LogWarning("[Paradox] " + e);
                    k.told = true;
                }
            }
        }

        private bool told;
    }

    // One value of one object, found again each time.
    internal sealed class Held<T> : Keep
    {
        private readonly Func<object> owner;
        private readonly Func<object, T> get;
        private readonly Action<object, T> set;
        private readonly Func<bool> on;
        private readonly Func<T, T> change;
        private object held;
        private T original;

        public Held(Func<object> owner, Func<object, T> get, Action<object, T> set, Func<bool> on, Func<T, T> change)
        {
            this.owner = owner;
            this.get = get;
            this.set = set;
            this.on = on;
            this.change = change;
        }

        protected override void Apply()
        {
            object now = on() ? owner() : null;
            if (!Alive(now)) now = null;
            if (!ReferenceEquals(now, held))
            {
                Undo();
                if (now == null) return;
                original = get(now);
                held = now;
            }
            if (held != null) set(held, change(original));
        }

        protected override void Undo()
        {
            object h = held;
            held = null;
            if (Alive(h)) set(h, original);
        }
    }

    // The same value of many objects, such as every module of the drillship.
    internal sealed class HeldAll<T> : Keep
    {
        private readonly Func<IEnumerable<object>> owners;
        private readonly Func<object, T> get;
        private readonly Action<object, T> set;
        private readonly Func<bool> on;
        private readonly Func<T, T> change;
        private readonly Dictionary<object, T> held = new Dictionary<object, T>();
        private long next;

        public HeldAll(Func<IEnumerable<object>> owners, Func<object, T> get, Action<object, T> set, Func<bool> on, Func<T, T> change)
        {
            this.owners = owners;
            this.get = get;
            this.set = set;
            this.on = on;
            this.change = change;
        }

        protected override void Apply()
        {
            if (!on())
            {
                Undo();
                return;
            }
            // Looking for them is the slow part, so it is done once a second.
            if (Environment.TickCount - next >= 0)
            {
                next = Environment.TickCount + 1000;
                var now = new HashSet<object>(owners().Where(Alive));
                foreach (object o in held.Keys.Where(o => !now.Contains(o)).ToList())
                {
                    if (Alive(o)) set(o, held[o]);
                    held.Remove(o);
                }
                foreach (object o in now)
                    if (!held.ContainsKey(o)) held.Add(o, get(o));
            }
            foreach (KeyValuePair<object, T> h in held)
                if (Alive(h.Key)) set(h.Key, change(h.Value));
        }

        protected override void Undo()
        {
            next = Environment.TickCount;
            if (held.Count == 0) return;
            foreach (KeyValuePair<object, T> h in held)
                if (Alive(h.Key)) set(h.Key, h.Value);
            held.Clear();
        }
    }
}
