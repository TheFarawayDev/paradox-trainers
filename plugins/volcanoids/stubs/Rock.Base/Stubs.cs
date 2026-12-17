// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
public struct ArraySlice<T>
{
    public global::ArraySlice<T>.Enumerator @GetEnumerator() => throw null;
    public T[] @ToArray() => throw null;
    public struct Enumerator
    {
        public T @Current { get => throw null; }
        public global::System.Boolean @MoveNext() => throw null;
    }
}
namespace System.Collections.Generic
{
    public struct ArrayReader<T>
    {
        public global::System.Int32 @Count { get => throw null; }
        public T this[global::System.Int32 @index] { get => throw null; }
    }
    public struct HashSetReader<T>
    {
        public global::System.Collections.Generic.HashSet<T>.Enumerator @GetEnumerator() => throw null;
    }
    public static class ListExtensions
    {
        public static T[] @ToArray<T>(this global::System.Collections.Generic.IReadOnlyList<T> @list) => throw null;
    }
}
