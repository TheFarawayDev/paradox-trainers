// Stat changes. RimWorld works out almost every ability of a person, animal, machine, weapon or
// building from a stat, and a stat can carry extra parts. A rule here adds one part to a stat while its
// cheat is on and takes it away again when it is off.
using System;
using System.Collections.Generic;
using RimWorld;
using Verse;

namespace ParadoxRimWorld
{
    internal enum Who { People, Animals, Mechs, Enemies, HeldWeapon, WornApparel, Building, Anything }

    internal sealed class StatRule
    {
        public Entry Source;
        public string Stat;
        public Who Who;
        public bool Times, Plus;       // neither: the stat becomes Amount
        public float Amount;           // toggles; a number cheat uses its own value
        public bool NoLimits;          // the stat's own minimum and maximum do not apply

        public bool Active => Source.Kind == Kind.Flag ? Source.On : Host.Connected && Host.Playing && Math.Abs(Source.Value - Source.Default) > 1e-6;
        public float Now => Source.Kind == Kind.Flag ? Amount : (float)Source.Value;
    }

    internal sealed class ParadoxStatPart : StatPart
    {
        public StatRule[] Rules = Array.Empty<StatRule>();
        public bool WasImmutable;
        public float Min, Max;

        public override void TransformValue(StatRequest req, ref float val)
        {
            bool mine = false;
            foreach (StatRule r in Rules)
            {
                if (!StatRules.Applies(r.Who, req)) continue;
                mine = true;
                if (r.Times) val *= r.Now;
                else if (r.Plus) val += r.Now;
                else val = r.Now;
            }
            // The stat's limits are lifted while a rule is on; everyone else keeps them.
            if (!mine && parentStat.postProcessCurve == null) val = Math.Max(Min, Math.Min(Max, val));
        }

        public override string ExplanationPart(StatRequest req) => null;
    }

    internal static class StatRules
    {
        private static readonly List<StatRule> all = new List<StatRule>();
        private static readonly Dictionary<StatDef, ParadoxStatPart> live = new Dictionary<StatDef, ParadoxStatPart>();
        private static string lastKey = "";

        public static void Add(StatRule r) => all.Add(r);

        public static bool Applies(Who who, StatRequest req)
        {
            Thing t = req.Thing;
            if (t == null) return false;
            Faction player = Faction.OfPlayerSilentFail;
            if (player == null) return false;
            switch (who)
            {
                case Who.Anything: return true;
                case Who.Building: return t is Building && t.Faction == player;
                case Who.HeldWeapon:
                    return t.ParentHolder is Pawn_EquipmentTracker eq && eq.pawn != null && eq.pawn.Faction == player;
                case Who.WornApparel:
                    return t.ParentHolder is Pawn_ApparelTracker ap && ap.pawn != null && ap.pawn.Faction == player;
            }
            Pawn p = t as Pawn;
            if (p == null) return false;
            switch (who)
            {
                case Who.People: return p.Faction == player && p.RaceProps.Humanlike;
                case Who.Animals: return p.Faction == player && p.RaceProps.Animal;
                case Who.Mechs: return p.Faction == player && p.RaceProps.IsMechanoid;
                case Who.Enemies: return p.Faction != player && p.HostileTo(player);
            }
            return false;
        }

        // Puts the parts of the active rules on their stats. Runs often; does nothing while nothing changed.
        public static void Refresh()
        {
            string key = "";
            for (int i = 0; i < all.Count; i++)
                if (all[i].Active) key += i + ",";
            if (key == lastKey) return;
            lastKey = key;
            var want = new Dictionary<StatDef, List<StatRule>>();
            foreach (StatRule r in all)
            {
                if (!r.Active) continue;
                StatDef def = DefDatabase<StatDef>.GetNamedSilentFail(r.Stat);
                if (def == null) continue;
                if (!want.TryGetValue(def, out var list)) want[def] = list = new List<StatRule>();
                list.Add(r);
            }
            foreach (StatDef def in new List<StatDef>(live.Keys))
                if (!want.ContainsKey(def)) Remove(def);
            foreach (var pair in want) Apply(pair.Key, pair.Value.ToArray());
        }

        private static void Apply(StatDef def, StatRule[] rules)
        {
            if (!live.TryGetValue(def, out ParadoxStatPart part))
            {
                part = new ParadoxStatPart { parentStat = def, Min = def.minValue, Max = def.maxValue, WasImmutable = def.immutable };
                live[def] = part;
                part.Rules = rules;
                var parts = def.parts == null ? new List<StatPart>() : new List<StatPart>(def.parts);
                parts.Add(part);
                def.parts = parts;
            }
            part.Rules = rules;
            bool free = Array.Exists(rules, r => r.NoLimits);
            def.minValue = !free ? part.Min : Array.Exists(rules, r => r.Now < 0f) ? -9999999f : Math.Min(part.Min, 0f);
            def.maxValue = free ? 9999999f : part.Max;
            def.immutable = false;
            def.Worker.SetCacheability(false);
        }

        private static void Remove(StatDef def)
        {
            ParadoxStatPart part = live[def];
            live.Remove(def);
            var parts = new List<StatPart>(def.parts);
            parts.Remove(part);
            def.parts = parts.Count == 0 ? null : parts;
            def.minValue = part.Min;
            def.maxValue = part.Max;
            def.immutable = part.WasImmutable;
            def.Worker.SetCacheability(part.WasImmutable);
        }
    }
}
