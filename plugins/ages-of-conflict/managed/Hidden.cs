// The fields the game keeps to itself. The tests check that each one is still there.
using System.Reflection;

namespace ParadoxAgesOfConflict
{
    public static class Hidden
    {
        private static readonly FieldInfo AttackTimer = typeof(NationLogic).GetField("attackTimer", BindingFlags.Instance | BindingFlags.NonPublic);

        internal static void AttackNow(NationLogic l) => AttackTimer.SetValue(l, 0f);

        public static bool AllFound => AttackTimer != null && AttackTimer.FieldType == typeof(float);
    }
}
