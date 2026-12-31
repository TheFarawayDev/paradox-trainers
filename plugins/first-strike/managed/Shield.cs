// Stands between the bombs and the countries while a cheat needs it: every hit in a single player match
// goes through the game's country controller, and this one passes on only what the cheats allow.
using System;
using System.Collections.Generic;
using System.Reflection;
using Blindflug.Countries;
using Blindflug.Countries.DamageSystem;
using Blindflug.FinalAtomicUnion;
using Blindflug.Superweapons;

namespace ParadoxFirstStrike
{
    internal sealed class Shield : Keep
    {
        private readonly Func<bool> safe, oneHit;
        private readonly List<(object owner, FieldInfo field, ICountryController real)> placed = new List<(object, FieldInfo, ICountryController)>();
        private object dealer;

        public Shield(Func<bool> safe, Func<bool> oneHit)
        {
            this.safe = safe;
            this.oneHit = oneHit;
        }

        protected override void Apply()
        {
            object now = safe() || oneHit() ? Cheats.Get<PointMeshCountDamageDealer>() : null;
            if (ReferenceEquals(now, dealer)) return;
            Undo();
            if (now == null) return;
            dealer = now;
            // The strategy of this game mode, which can sit inside another one.
            object at = now;
            for (int i = 0; i < 8 && at != null; i++)
            {
                Place(at);
                at = Hidden.Field(at.GetType(), typeof(IDamageStrategy))?.GetValue(at);
            }
            // These two reach the countries without it.
            Place(Cheats.Get<DirtyBombController>());
            Place(Cheats.Get<CobaltBombController>());
        }

        private void Place(object owner)
        {
            FieldInfo f = owner != null ? Hidden.Field(owner.GetType(), typeof(ICountryController)) : null;
            if (!(f?.GetValue(owner) is ICountryController real) || real is Filter) return;
            f.SetValue(owner, new Filter(real, safe, oneHit));
            placed.Add((owner, f, real));
        }

        protected override void Undo()
        {
            dealer = null;
            foreach (var p in placed) p.field.SetValue(p.owner, p.real);
            placed.Clear();
        }

        private sealed class Filter : ICountryController
        {
            private readonly ICountryController real;
            private readonly Func<bool> safe, oneHit;

            public Filter(ICountryController real, Func<bool> safe, Func<bool> oneHit)
            {
                this.real = real;
                this.safe = safe;
                this.oneHit = oneHit;
            }

            private bool Protected(int id) => Host.Playing && safe() && Cheats.IsMine(id);

            public ICountry GetCountry(int id) => real.GetCountry(id);

            public void DealDamage(int id, float damage)
            {
                if (Protected(id)) return;
                if (damage > 0f && Host.Playing && oneHit() && !Cheats.IsMine(id))
                    damage = Math.Max(damage, 2f * (real.GetCountry(id)?.MaxHitPoints ?? 0f));
                real.DealDamage(id, damage);
            }

            public ICountry PrepareForNation(int country, bool asCapital, int superpower) => real.PrepareForNation(country, asCapital, superpower);

            public void StunCountry(int id, float duration)
            {
                if (!Protected(id)) real.StunCountry(id, duration);
            }

            public void BlockPermanently(int id)
            {
                if (!Protected(id)) real.BlockPermanently(id);
            }
        }
    }

    // The fields the game keeps to itself. The tests check that each one is still there.
    public static class Hidden
    {
        internal static FieldInfo Field(Type owner, Type kind)
        {
            for (Type t = owner; t != null; t = t.BaseType)
                foreach (FieldInfo f in t.GetFields(BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                    if (f.FieldType == kind) return f;
            return null;
        }

        internal static FieldInfo Field(Type owner, string name) => owner.GetField(name, BindingFlags.Instance | BindingFlags.NonPublic);

        public static bool AllFound =>
            Field(typeof(PointMeshCountDamageDealer), typeof(IDamageStrategy)) != null
            && Field(typeof(FauCapitalDamageStrategy), typeof(IDamageStrategy)) != null
            && Field(typeof(RegularDamageStrategy), typeof(ICountryController)) != null
            && Field(typeof(InstantDeathDamageStrategy), typeof(ICountryController)) != null
            && Field(typeof(IceAgeDamageStrategy), typeof(ICountryController)) != null
            && Field(typeof(DirtyBombController), typeof(ICountryController)) != null
            && Field(typeof(CobaltBombController), typeof(ICountryController)) != null
            && HeldKey.Key?.FieldType == typeof(UnityEngine.KeyCode)
            && HeldKey.Changed?.FieldType == typeof(Action<bool>);
    }
}
