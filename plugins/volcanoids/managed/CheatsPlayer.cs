// The player: health, armor, movement and where they are.
using System;
using UnityEngine;
using UnityEngine.Networking;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static PlayerHealth MyHealth => Me.GetComponent<PlayerHealth>();
        private static Armor MyArmor => Me.GetComponent<Armor>();
        private static Stamina MyStamina() => Me.GetComponent<Stamina>();
        private static PlayerMovement MyLegs() => Me.GetComponent<PlayerMovement>();
        private static CharacterActuator MyBody() => Me.GetComponent<CharacterActuator>();
        private static bool Alive() => MyHealth != null && !MyHealth.IsDead;

        private static Vector3? marked;

        private static void Wear(string name)
        {
            foreach (ArmorDefinition a in RuntimeAssetDatabase.Get<ArmorDefinition>())
            {
                if (a == null || a.name != name) continue;
                MyArmor.SetArmor(a, 1f);
                return;
            }
            Tell("That armor is not in this version of the game.", false);
        }

        private static void Leg(string id, System.Reflection.FieldInfo field) =>
            Times(PLAYER, id, MyLegs, p => (float)field.GetValue(p), (p, v) => field.SetValue(p, v));

        private delegate ref float BodyValue(ref CharacterActuator.Constants c);

        private static void Body(string id, BodyValue value) =>
            Times(PLAYER, id, MyBody,
                b =>
                {
                    var c = (CharacterActuator.Constants)Hidden.Body.GetValue(b);
                    return value(ref c);
                },
                (b, v) =>
                {
                    var c = (CharacterActuator.Constants)Hidden.Body.GetValue(b);
                    value(ref c) = v;
                    Hidden.Body.SetValue(b, c);
                });

        private static void RegisterPlayer()
        {
            Switch(PLAYER, "infinite_health", r => r.InfiniteHealth, (r, v) => r.InfiniteHealth = v).Each = () =>
            {
                if (Alive() && MyHealth.Level < 1f) MyHealth.Level = 1f;
            };
            Flag(PLAYER, "infinite_armor", null, () =>
            {
                Armor a = MyArmor;
                if (a != null && a.Definition != null && a.Level < 1f) a.SetArmor(a.Definition, 1f);
            });
            Flag(PLAYER, "infinite_stamina", null, () => MyStamina().Level = 1f);
            Entry hidden = Flag(PLAYER, "enemies_ignore_you");
            new Held<bool>(() => Me.GetComponent<Target>(), o => ((Target)o).enabled, (o, v) => { if (((Target)o).enabled != v) ((Target)o).enabled = v; }, () => hidden.On, v => false);
            Switch(PLAYER, "survive_eruptions", r => r.DisableBlastDeath, (r, v) => r.DisableBlastDeath = v);

            Number(PLAYER, "health", Kind.Int, () => MyHealth.CurrentHP, v => MyHealth.CurrentHP = (float)Math.Max(1, v), Alive);
            Number(PLAYER, "max_health", Kind.Int, () => MyHealth.MaxHP, v => MyHealth.MaxHP = (int)Math.Max(1, v), Alive);
            Number(PLAYER, "armor", Kind.Int, () => MyArmor.HP, v =>
            {
                Armor a = MyArmor;
                a.SetArmor(a.Definition, Mathf.Clamp01((float)v / a.Definition.MaxHP));
            }, () => MyArmor != null && MyArmor.Definition != null);
            Number(PLAYER, "max_stamina", Kind.Int, () => MyStamina().MaxStamina, v => MyStamina().MaxStamina = (float)Math.Max(1, v));
            Times(PLAYER, "stamina_recovery", MyStamina, s => s.Recharge, (s, v) => s.Recharge = v);

            Button(PLAYER, "heal_now", () => MyHealth.Level = 1f, Alive);
            Button(PLAYER, "revive_now", () => Me.GetComponent<PlayerRespawn>().Revive(1f, Me.GetComponent<NetworkIdentity>()),
                () => Me.GetComponent<PlayerRespawn>() != null && Me.GetComponent<PlayerRespawn>().CanRevive);
            Button(PLAYER, "wear_copper", () => Wear("CopperArmor"), Alive);
            Button(PLAYER, "wear_iron", () => Wear("IronArmor"), Alive);
            Button(PLAYER, "wear_titanium", () => Wear("TitaniumArmor"), Alive);

            Leg("run_speed", Hidden.RunSpeed);
            Leg("sprint_speed", Hidden.SprintSpeed);
            Leg("crouch_speed", Hidden.CrouchSpeed);
            Leg("ladder_speed", Hidden.LadderSpeed);
            Body("jump_height", (ref CharacterActuator.Constants c) => ref c.JumpSpeed);
            Body("gravity", (ref CharacterActuator.Constants c) => ref c.GravityMultiplier);

            Button(PLAYER, "go_to_drillship", () => PlayerSafeGuard.ResetPlayer(Me), () => HasShip() && Alive());
            Button(PLAYER, "mark_position", () =>
            {
                marked = Me.transform.position;
                Tell("Position saved.");
            }, Alive);
            Button(PLAYER, "go_to_mark", () => MoveTo(marked.Value), () => marked.HasValue && Alive());
        }
    }
}
