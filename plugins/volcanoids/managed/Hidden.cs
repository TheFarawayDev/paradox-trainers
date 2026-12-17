// The fields and functions the game keeps to itself. The tests check that each one is still there.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

namespace ParadoxVolcanoids
{
    public static class Hidden
    {
        private const BindingFlags Any = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        private static readonly List<MemberInfo> all = new List<MemberInfo>();

        internal static readonly FieldInfo RunSpeed = Field<PlayerMovement>("m_runSpeed", typeof(float));
        internal static readonly FieldInfo SprintSpeed = Field<PlayerMovement>("m_sprintSpeed", typeof(float));
        internal static readonly FieldInfo CrouchSpeed = Field<PlayerMovement>("m_crouchSpeed", typeof(float));
        internal static readonly FieldInfo LadderSpeed = Field<PlayerMovement>("m_ladderSpeed", typeof(float));
        internal static readonly FieldInfo Body = Field<CharacterActuator>("m_constants", typeof(CharacterActuator.Constants));
        internal static readonly FieldInfo WeaponModifications = Field<Weapon>("m_modifications", typeof(WeaponModification[]));
        internal static readonly FieldInfo ReloadCooldown = Field<WeaponReloader>("m_reloadCooldown", typeof(float));
        internal static readonly FieldInfo PassableArea = Field<TrainUpgrades>("m_passableMaterialAreaMask", typeof(int));
        internal static readonly FieldInfo Energy = Field<TrainRuntime>("m_energy", typeof(float));
        internal static readonly FieldInfo Temperature = Field<DrillshipTemperature>("m_drillshipTemperature", typeof(float));
        internal static readonly FieldInfo FactoryInputs = Field<FactoryStation>("m_loadedInputs", typeof(Recipe));
        internal static readonly FieldInfo TableInputs = Field<Worktable>("m_loadedInputs", typeof(Recipe));
        internal static readonly FieldInfo TableInputAmount = Field<Worktable>("m_loadedInputAmount", typeof(int));
        internal static readonly FieldInfo TableManual = Field<Worktable>("m_manual", typeof(bool));
        internal static readonly FieldInfo DroneMining = Field<MiningDrone>("m_miningAmount", typeof(int));
        internal static readonly FieldInfo MissionTime = Field<DrillshipMissionInfo>("m_remainingTime", typeof(float));
        internal static readonly FieldInfo WorkTime = Field<CogWorkMission>("m_remainingTime", typeof(float));
        internal static readonly FieldInfo IslandTime = Field<Island>("m_normalizedTime", typeof(float));
        internal static readonly MethodInfo Notice = Method(typeof(HudNotifications), "AddInternal", 8);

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

        public static bool AllFound => all.Count == 19 && all.All(m => m != null);
    }
}
