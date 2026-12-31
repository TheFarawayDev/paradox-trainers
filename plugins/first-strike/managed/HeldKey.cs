// The game picks several countries at once while Ctrl, Shift or the Windows key is down, and leaves the
// country menu closed for as long. It only notices the end of that when it sees the key come up. Leaving the
// game with the Windows key, as people do to reach Paradox, hides that from it: the key then counts as held
// until the match ends and no country opens its menu any more. This lets go of a key nobody holds.
using System;
using System.Reflection;
using Blindflug.Hotkeys;
using Blindflug.InputUtilities;
using UnityEngine;

namespace ParadoxFirstStrike
{
    internal sealed class HeldKey : Keep
    {
        internal static readonly FieldInfo Key = Hidden.Field(typeof(MultiselectReporter), "_activeKey");
        internal static readonly FieldInfo Changed = Hidden.Field(typeof(MultiselectReporter), "MultiselectChanged");

        private object seen;
        private int times;

        protected override void Apply()
        {
            var reporter = Cheats.Get<MultiselectReporter>();
            KeyCode key = reporter != null ? (KeyCode)Key.GetValue(reporter) : KeyCode.None;
            if (key == KeyCode.None || !Application.isFocused || KeyboardKeys.IsPressed(key))
            {
                times = 0;
                return;
            }
            if (!ReferenceEquals(seen, reporter)) times = 0;
            seen = reporter;
            // The game gets the time to see it by itself first.
            if (++times < 4) return;
            times = 0;
            Key.SetValue(reporter, KeyCode.None);
            ((Action<bool>)Changed.GetValue(reporter))?.Invoke(false);
        }

        protected override void Undo()
        {
            seen = null;
            times = 0;
        }
    }
}
