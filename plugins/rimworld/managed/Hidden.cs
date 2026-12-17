// The few fields the game keeps to itself. The tests check that each one is still there.
using System;
using System.Reflection;
using RimWorld;

namespace ParadoxRimWorld
{
    public static class Hidden
    {
        private const BindingFlags Any = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;

        internal static readonly FieldInfo ShieldEnergy = Of(typeof(CompShield), "energy");
        internal static readonly FieldInfo GearCharges = Of(typeof(CompApparelVerbOwner_Charged), "remainingCharges");
        internal static readonly FieldInfo TurretCooldown = Of(typeof(Building_TurretGun), "burstCooldownTicksLeft");
        internal static readonly FieldInfo Fullness = Of(typeof(CompHasGatherableBodyResource), "fullness");
        internal static readonly FieldInfo EggProgress = Of(typeof(CompEggLayer), "eggProgress");

        private static FieldInfo Of(Type t, string name) => t.GetField(name, Any);

        public static bool AllFound => ShieldEnergy != null && GearCharges != null && TurretCooldown != null && Fullness != null && EggProgress != null;
    }
}
