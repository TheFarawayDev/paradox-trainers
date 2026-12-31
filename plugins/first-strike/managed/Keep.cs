// Values of the game that a cheat holds at something else for a while. Each one is put back when its
// cheat ends, when Paradox goes away, and when the game moves on to another object.
using System;
using System.Collections.Generic;

namespace ParadoxFirstStrike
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

    // One value of one object, found again each time. When the game changes it meanwhile, that is what is put
    // back in the end.
    internal sealed class Held<T> : Keep
    {
        private readonly Func<object> owner;
        private readonly Func<object, T> get;
        private readonly Action<object, T> set;
        private readonly Func<bool> on;
        private readonly Func<T, T> change;
        private object held;
        private T original, last;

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
            else if (held != null)
            {
                T seen = get(held);
                if (!EqualityComparer<T>.Default.Equals(seen, last)) original = seen;
            }
            if (held == null) return;
            set(held, change(original));
            last = get(held);
        }

        protected override void Undo()
        {
            object h = held;
            held = null;
            if (Alive(h)) set(h, original);
        }
    }
}
