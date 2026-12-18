// The fields and functions the game keeps to itself. The tests check that each one is still there.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

namespace ParadoxWorldBox
{
    public static class Hidden
    {
        private const BindingFlags Any = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        private static readonly List<MemberInfo> all = new List<MemberInfo>();

        private static readonly FieldInfo MapStats = Field<MapBox>("map_stats", typeof(MapStats));
        private static readonly FieldInfo Ages = Field<MapBox>("era_manager", typeof(WorldAgeManager));
        private static readonly FieldInfo ActorData = Field<Actor>("data", typeof(ActorData));
        private static readonly MethodInfo KingLeft = Method(typeof(Kingdom), "kingLeftEvent", 0);

        internal static MapStats Stats(MapBox w) => (MapStats)MapStats.GetValue(w);
        internal static WorldAgeManager AgesOf(MapBox w) => (WorldAgeManager)Ages.GetValue(w);
        internal static ActorData Data(Actor a) => (ActorData)ActorData.GetValue(a);
        internal static void KingLeaves(Kingdom k) => KingLeft.Invoke(k, null);

        private static FieldInfo Field<T>(string name, Type type)
        {
            FieldInfo f = typeof(T).GetField(name, Any);
            if (f != null && f.FieldType != type) f = null;
            all.Add(f);
            return f;
        }

        private static MethodInfo Method(Type t, string name, int parameters)
        {
            MethodInfo m = t.GetMethods(Any).FirstOrDefault(x => x.Name == name && x.GetParameters().Length == parameters);
            all.Add(m);
            return m;
        }

        public static bool AllFound => all.Count == 4 && all.All(m => m != null);
    }
}
