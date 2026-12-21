// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
namespace UnityEngine
{
    public class Awaitable
    {
        public Awaitable() { }
        public static global::UnityEngine.MainThreadAwaitable @MainThreadAsync() => throw null;
    }
    public class Behaviour : global::UnityEngine.Component
    {
        public Behaviour() { }
    }
    public class Component : global::UnityEngine.Object
    {
        public Component() { }
    }
    public class Debug
    {
        public Debug() { }
        public static void @Log(global::System.Object @message) => throw null;
        public static void @LogError(global::System.Object @message) => throw null;
        public static void @LogWarning(global::System.Object @message) => throw null;
    }
    public struct MainThreadAwaitable
    {
        public global::UnityEngine.MainThreadAwaitable @GetAwaiter() => throw null;
        public void @OnCompleted(global::System.Action @continuation) => throw null;
    }
    public class MonoBehaviour : global::UnityEngine.Behaviour
    {
        public MonoBehaviour() { }
    }
    public class Object
    {
        public Object() { }
        public static global::System.Boolean operator ==(global::UnityEngine.Object @x, global::UnityEngine.Object @y) => throw null;
        public static global::System.Boolean operator !=(global::UnityEngine.Object @x, global::UnityEngine.Object @y) => throw null;
    }
    public class Time
    {
        public Time() { }
        public static global::System.Single @timeScale { set { } }
    }
}
