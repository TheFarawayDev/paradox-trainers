// The members the game keeps to itself. The tests check that each one is still there.
using System.Reflection;
using Game.Reputation;

namespace ParadoxRailroader
{
    public static class Hidden
    {
        private static readonly PropertyInfo Reputation = typeof(ReputationTracker).GetProperty("Reputation", BindingFlags.Instance | BindingFlags.Public);

        internal static void SetReputation(ReputationTracker r, float value) => Reputation.GetSetMethod(true).Invoke(r, new object[] { value });

        public static bool AllFound => Reputation != null && Reputation.GetSetMethod(true) != null && Reputation.PropertyType == typeof(float);
    }
}
