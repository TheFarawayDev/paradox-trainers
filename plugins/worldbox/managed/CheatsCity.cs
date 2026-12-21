// What the city keeps in its storage: of the creature you selected, or else the last city you opened.
using System;

namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        // The game's ids; the list in the cheat file has an option for each.
        internal static readonly string[] resources =
        {
            "gold", "wood", "stone", "common_metals", "silver", "mythril", "adamantine", "gems", "bones", "leather",
            "dragon_scales", "fertilizer", "wheat", "bread", "meat", "fish", "sushi", "berries", "bananas", "coconut",
            "lemons", "peppers", "mushrooms", "herbs", "honey", "jam", "pie", "burger", "candy", "tea", "cider", "ale",
            "crystal_salt", "desert_berries", "evil_beets", "worms", "snow_cucumbers", "celestial_avocado", "pine_cones",
        };

        private static bool HasStorage() => city != null && city.hasStorages();

        private static void RegisterCity()
        {
            Button(MONEY, "fill_city", () => Fill(city), HasStorage);
            Button(MONEY, "fill_all_cities", () =>
            {
                int n = 0;
                foreach (City c in World.world.cities.list)
                    if (c != null && c.isAlive() && c.hasStorages())
                    {
                        Fill(c);
                        n++;
                    }
                Tell(n == 1 ? "Filled the storage of 1 city." : "Filled the storage of " + n + " cities.");
            });
            Switch(MONEY, "infinite_city_resources", DebugOption.CityInfiniteResources);
            // The ones used most have a row of their own; the list reaches all of them.
            foreach (string r in new[] { "gold", "wood", "stone", "common_metals", "silver", "mythril", "adamantine", "gems", "bread" })
                Number(MONEY, "res_" + r, Kind.Int, () => city.getResourcesAmount(r), v => SetAmount(city, r, Math.Max(0, (int)v)), HasStorage);
            Choice(MONEY, "res_choice");
            Number(MONEY, "res_amount", Kind.Int, () => city.getResourcesAmount(Chosen()), v => SetAmount(city, Chosen(), Math.Max(0, (int)v)), () => HasStorage() && Chosen() != null);
        }

        private static string Chosen()
        {
            uint picked = Host.Find("res_choice").Picked;
            return picked == 0 ? null : Array.Find(resources, r => Host.Key32(r) == picked);
        }

        private static void SetAmount(City c, string id, int want)
        {
            int now = c.getResourcesAmount(id);
            if (want < now)
            {
                c.takeResource(id, now - want);
                return;
            }
            // A stockpile holds only so much of each thing; the next one takes the rest.
            for (int i = 0; i < 20 && now < want; i++)
            {
                if (c.addResourcesToRandomStockpile(id, want - now) == 0) break;
                int after = c.getResourcesAmount(id);
                if (after <= now) break;
                now = after;
            }
        }

        private static void Fill(City c)
        {
            if (c == null || !c.hasStorages()) return;
            foreach (string id in resources)
                if (AssetManager.resources.get(id) != null) SetAmount(c, id, 999);
        }
    }
}
