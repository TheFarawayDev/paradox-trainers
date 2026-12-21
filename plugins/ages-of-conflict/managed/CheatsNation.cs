// Your nation: its gold, its army, its land and its puppets.
using System;
using System.Collections.Generic;

namespace ParadoxAgesOfConflict
{
    internal static partial class Cheats
    {
        private const int MostGold = 1000000;   // the game keeps no more than this

        private static void RegisterNation()
        {
            Button(PLAYER, "make_mine", () => mine = selected, HasSelected);
            Flag(PLAYER, "land_safe", run: KeepLand, switched: on => land.Clear());
            Flag(PLAYER, "no_revolts", run: () =>
            {
                if (mine == null) return;
                foreach (City c in mine.cities) c.RevoltProgress = 0;
                foreach (Nation p in Puppets(mine)) p.Loyalty = 100;
            });
            Button(PLAYER, "keep_land", () =>
            {
                foreach (LandTile t in new List<LandTile>(mine.occupiedTiles)) t.SetRightfulOwner(mine);
                foreach (City c in new List<City>(mine.cities)) c.SetRightfulOwner(mine);
                MySingleton<Map>.Instance.UpdateNationTilesOnMap(mine);
            }, HasMine);
            Button(PLAYER, "annex_selected", () => Take(selected), HasOther);
            Button(PLAYER, "annex_neighbours", () =>
            {
                foreach (Nation n in new List<Nation>(mine.neighbours))
                    if (n != null && !n.destroyed && n != mine) Take(n);
            }, HasMine);
            Button(PLAYER, "puppet_selected", () => MySingleton<Events>.Instance.ManualPuppet(mine, selected), HasOther);
            Button(PLAYER, "ally_selected", () => MySingleton<Events>.Instance.ManualAlly(mine, selected), HasOther);
            Number(PLAYER, "loyalty", Kind.Int, () => selected.Loyalty, v => selected.Loyalty = (int)v, SelectedPuppet);
            Number(PLAYER, "autonomy", Kind.Int, () => selected.Autonomy, v => selected.Autonomy = (int)v, SelectedPuppet);
        }

        private static bool SelectedPuppet() => selected != null && selected.IsPuppet();

        private static IEnumerable<Nation> Puppets(Nation n)
        {
            foreach (int id in new List<int>(n.puppetIds)) yield return Events.GetN(id);
        }

        private static void Take(Nation n) => MySingleton<Events>.Instance.ManualAnnex(mine, n, true);

        // ------------------------------------------------------------ land that comes back
        private static readonly HashSet<LandTile> land = new HashSet<LandTile>();
        private static Nation landOf;

        private static void KeepLand()
        {
            if (landOf != mine)
            {
                land.Clear();
                landOf = mine;
            }
            if (mine == null) return;
            foreach (LandTile t in land)
                if (t.owner != mine && !t.isTheCapital()) t.SeizeTile(mine);
            land.UnionWith(mine.tiles);
        }

        // ------------------------------------------------------------ gold
        private static void RegisterMoney()
        {
            Number(MONEY, "gold", Kind.Int, () => selected.StoredBns, v => selected.StoredBns = (int)v, HasSelected);
            Button(MONEY, "add_gold", () => selected.StoredBns += 10000, HasSelected);
            Flag(MONEY, "unlimited_gold", run: () =>
            {
                if (mine != null && mine.StoredBns < MostGold) mine.StoredBns = MostGold;
            });
            Number(MONEY, "extra_income", Kind.Int, () => selected.customBns, v => selected.customBns = (int)v, HasSelected);
            Button(MONEY, "broke_rivals", () =>
            {
                foreach (Nation n in Others()) n.StoredBns = 0;
            }, HasMine);
        }

        // ------------------------------------------------------------ the army
        // The game counts the other way round: 0 is the best army and 11 the worst.
        private static void RegisterArmy()
        {
            Number(UNITS, "army_strength", Kind.Int, () => 11 - selected.combatEfficiency, v => selected.combatEfficiency = 11 - Math.Max(0, Math.Min(11, (int)v)), HasSelected);
            Entry strongest = Flag(UNITS, "strongest_army");
            new Held<bool>(() => mine, o => ((Nation)o).ceLock, (o, v) => ((Nation)o).ceLock = v, () => strongest.On, v => true);
            new Held<int>(() => mine, o => ((Nation)o).combatEfficiency, (o, v) => ((Nation)o).combatEfficiency = v, () => strongest.On, v => 0);
            Flag(UNITS, "weak_enemies", run: () =>
            {
                if (mine == null) return;
                foreach (int id in mine.GetWarEnemies()) Events.GetN(id).combatEfficiency = 11;
            });
            Flag(UNITS, "fast_conquest", each: () =>
            {
                if (mine != null && mine.IsAtWar() && mine.nlogic != null) Hidden.AttackNow(mine.nlogic);
            });
        }
    }
}
