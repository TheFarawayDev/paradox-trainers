// Members of the game that are reached by name: private ones, and those whose types come from XNA,
// the game's graphics library, which the helper is built without.
using System;
using System.Reflection;
using Terraria;

namespace ParadoxTerraria
{
    internal static class Hidden
    {
        private const BindingFlags Any = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance;

        private static readonly FieldInfo position = typeof(Entity).GetField("position", Any);
        private static readonly FieldInfo velocity = typeof(Entity).GetField("velocity", Any);
        private static readonly Type vector = position != null ? position.FieldType : null;
        private static readonly FieldInfo x = vector != null ? vector.GetField("X") : null;
        private static readonly FieldInfo y = vector != null ? vector.GetField("Y") : null;
        private static readonly PropertyInfo mouseWorld = typeof(Main).GetProperty("MouseWorld", Any);
        private static readonly MethodInfo teleport = vector != null ? typeof(Player).GetMethod("Teleport", Any, null, new[] { vector, typeof(int), typeof(int) }, null) : null;
        private static readonly FieldInfo spawnRate = typeof(NPC).GetField("defaultSpawnRate", Any);
        private static readonly FieldInfo maxSpawns = typeof(NPC).GetField("defaultMaxSpawns", Any);
        private static readonly Type sandstorm = typeof(Main).Assembly.GetType("Terraria.GameContent.Events.Sandstorm");
        private static readonly MethodInfo startSandstorm = sandstorm != null ? sandstorm.GetMethod("StartSandstorm", Any, null, Type.EmptyTypes, null) : null;
        private static readonly MethodInfo stopSandstorm = sandstorm != null ? sandstorm.GetMethod("StopSandstorm", Any, null, Type.EmptyTypes, null) : null;

        public static bool AllFound =>
            position != null && velocity != null && x != null && y != null && mouseWorld != null && teleport != null && spawnRate != null &&
            maxSpawns != null && startSandstorm != null && stopSandstorm != null;

        // Where something is, in pixels (its top left corner), as a copy the game keeps for itself.
        public static object Position(Entity e) => position.GetValue(e);
        public static void SetPosition(Entity e, object at) => position.SetValue(e, at);
        public static void Stop(Entity e) => velocity.SetValue(e, Activator.CreateInstance(vector));
        public static float X(Entity e) => (float)x.GetValue(position.GetValue(e));
        public static float Y(Entity e) => (float)y.GetValue(position.GetValue(e));

        private static object Vector(float vx, float vy)
        {
            object v = Activator.CreateInstance(vector);
            x.SetValue(v, vx);
            y.SetValue(v, vy);
            return v;
        }

        // Sends the player to the spot under the mouse pointer, as the Rod of Discord does.
        public static void TeleportToMouse(Player p)
        {
            object m = mouseWorld.GetValue(null);
            float mx = (float)x.GetValue(m), my = (float)y.GetValue(m);
            teleport.Invoke(p, new[] { Vector(mx - p.width / 2f, my - p.height), (object)1, (object)0 });
        }

        public static int SpawnRate
        {
            get => (int)spawnRate.GetValue(null);
            set => spawnRate.SetValue(null, value);
        }

        public static int MaxSpawns
        {
            get => (int)maxSpawns.GetValue(null);
            set => maxSpawns.SetValue(null, value);
        }

        public static void Sandstorm(bool start) => (start ? startSandstorm : stopSandstorm).Invoke(null, null);
    }
}
