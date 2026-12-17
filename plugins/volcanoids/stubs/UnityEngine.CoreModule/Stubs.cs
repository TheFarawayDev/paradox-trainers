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
        public global::System.Boolean @enabled { get => throw null; set { } }
    }
    public class Component : global::UnityEngine.Object
    {
        public Component() { }
        public global::UnityEngine.Transform @transform { get => throw null; }
        public global::UnityEngine.GameObject @gameObject { get => throw null; }
        public T @GetComponent<T>() => throw null;
        public T @GetComponentInChildren<T>(global::System.Boolean @includeInactive) => throw null;
        public T @GetComponentInChildren<T>() => throw null;
        public T @GetComponentInParent<T>() => throw null;
        public T[] @GetComponentsInChildren<T>(global::System.Boolean @includeInactive) => throw null;
        public T[] @GetComponentsInChildren<T>() => throw null;
    }
    public class Debug
    {
        public Debug() { }
        public static void @LogError(global::System.Object @message) => throw null;
        public static void @LogWarning(global::System.Object @message) => throw null;
    }
    public enum FindObjectsSortMode : int { @None = 0, @InstanceID = 1 }
    public class GameObject : global::UnityEngine.Object
    {
        public GameObject() { }
        public global::UnityEngine.Transform @transform { get => throw null; }
        public T @AddComponent<T>() where T : global::UnityEngine.Component => throw null;
        public T @GetComponent<T>() => throw null;
        public T @GetComponentInChildren<T>(global::System.Boolean @includeInactive) => throw null;
    }
    public struct MainThreadAwaitable
    {
        public global::UnityEngine.MainThreadAwaitable @GetAwaiter() => throw null;
        public void @OnCompleted(global::System.Action @continuation) => throw null;
    }
    public struct Mathf
    {
        public static global::System.Single @Clamp(global::System.Single @value, global::System.Single @min, global::System.Single @max) => throw null;
        public static global::System.Single @Clamp01(global::System.Single @value) => throw null;
    }
    public class MonoBehaviour : global::UnityEngine.Behaviour
    {
        public MonoBehaviour() { }
    }
    public class Object
    {
        public Object() { }
        public global::System.String @name { get => throw null; }
        public static void @Destroy(global::UnityEngine.Object @obj) => throw null;
        public static T[] @FindObjectsByType<T>(global::UnityEngine.FindObjectsSortMode @sortMode) where T : global::UnityEngine.Object => throw null;
        public static T @Instantiate<T>(T @original) where T : global::UnityEngine.Object => throw null;
        public static global::System.Boolean operator ==(global::UnityEngine.Object @x, global::UnityEngine.Object @y) => throw null;
        public static global::System.Boolean operator !=(global::UnityEngine.Object @x, global::UnityEngine.Object @y) => throw null;
    }
    public class ScriptableObject : global::UnityEngine.Object
    {
        public ScriptableObject() { }
    }
    public class Time
    {
        public Time() { }
        public static global::System.Single @time { get => throw null; }
        public static global::System.Single @unscaledTime { get => throw null; }
        public static global::System.Single @timeScale { get => throw null; set { } }
    }
    public class Transform : global::UnityEngine.Component
    {
        public Transform() { }
        public global::UnityEngine.Vector3 @position { get => throw null; set { } }
    }
    public struct Vector3
    {
        public global::System.Single @sqrMagnitude { get => throw null; }
        public static global::UnityEngine.Vector3 operator -(global::UnityEngine.Vector3 @a, global::UnityEngine.Vector3 @b) => throw null;
    }
}
