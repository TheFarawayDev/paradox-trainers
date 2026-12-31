// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
namespace Zenject
{
    public abstract class Context : global::UnityEngine.MonoBehaviour
    {
        public Context() { }
        public virtual global::Zenject.DiContainer @Container { get => throw null; }
    }
    public class DiContainer
    {
        public DiContainer() { }
        public TContract @TryResolve<TContract>() where TContract : class => throw null;
    }
    public abstract class RunnableContext : global::Zenject.Context
    {
        public RunnableContext() { }
    }
    public class SceneContext : global::Zenject.RunnableContext
    {
        public SceneContext() { }
        public global::System.Boolean @HasResolved { get => throw null; }
    }
}
