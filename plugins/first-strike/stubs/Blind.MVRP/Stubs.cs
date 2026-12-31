// Written by stubgen: only names and shapes, for compiling. The game has the real thing.
#pragma warning disable
namespace Blind.MVRP.Model
{
    public interface IModel
    {
    }
}
namespace Blind.MVRP.Storage
{
    public interface IEntitiesStorage<TEntity> where TEntity : global::Blind.MVRP.Model.IModel
    {
        public global::System.Collections.Generic.IReadOnlyList<TEntity> @Entities { get => throw null; }
    }
    public interface ISingletonStorage<TModel> : global::Blind.MVRP.Storage.IEntitiesStorage<TModel> where TModel : global::Blind.MVRP.Model.IModel
    {
        public TModel @Value { get => throw null; }
    }
}
