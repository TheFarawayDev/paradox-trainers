// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public abstract class Definition : global::LocalizedScriptableObject
{
    public Definition() { }
}
public struct GUID
{
    public static global::GUID @Parse(global::System.String @guid) => throw null;
}
public abstract class LocalizedScriptableObject : global::UnityEngine.ScriptableObject
{
    public LocalizedScriptableObject() { }
}
public class Player : global::UnityEngine.Networking.NetworkBehaviour
{
    public Player() { }
    public static global::UnityEngine.GameObject @Local { get => throw null; }
}
public abstract class Property : global::Definition
{
    public Property() { }
}
public class PropertySet
{
    public PropertySet() { }
    public PropertySet(global::System.Int32 @defaultCapacity) => throw null;
    public void @Set(global::Property @property, global::PropertyValue @value) => throw null;
}
public struct PropertySetReader
{
    public static global::PropertySetReader @EmptySet;
    public static implicit operator global::PropertySetReader(global::PropertySet @propertySet) => throw null;
}
public struct PropertyValue
{
    public static implicit operator global::PropertyValue(global::System.Int32 @value) => throw null;
    public static implicit operator global::PropertyValue(global::UnityEngine.ScriptableObject @value) => throw null;
}
public abstract class RuntimeAssetCache<T> where T : class, new()
{
    public RuntimeAssetCache() { }
    public static T @Instance { get => throw null; }
}
public static class RuntimeAssetDatabase
{
    public static global::ArraySlice<TDefinition> @Get<TDefinition>() where TDefinition : global::Definition => throw null;
    public static global::System.Boolean @TryGetPrefab(global::GUID @guid, out global::UnityEngine.GameObject @prefab) => throw null;
}
public abstract class TrackingBehaviour<TBehaviour> : global::UnityEngine.MonoBehaviour where TBehaviour : global::TrackingBehaviour<TBehaviour>
{
    public TrackingBehaviour() { }
}
