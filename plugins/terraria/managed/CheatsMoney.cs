// Coins, and the amount of the item in hand. Terraria's money is items: copper, silver, gold and
// platinum coins in the inventory, 100 of each making one of the next.
using System;
using Terraria;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        // The coins' names in Terraria.ID.ItemID, smallest first.
        private static readonly string[] coins = { "CopperCoin", "SilverCoin", "GoldCoin", "PlatinumCoin" };
        private const int InventorySlots = 58;   // the main inventory, its coin slots and its ammo slots
        private const int FirstCoinSlot = 50, CoinSlots = 4;
        private static long keptMoney = -1;

        private static void RegisterMoney()
        {
            foreach (string c in new[] { "PlatinumCoin", "GoldCoin" })
            {
                string coin = c;
                Number(MONEY, "coins_" + coin.Replace("Coin", "").ToLowerInvariant(), Kind.Int, () => Count(me, Id("ItemID", coin)),
                    v => SetCount(me, Id("ItemID", coin), Math.Max(0, (int)v)), Alive);
            }
            Button(MONEY, "add_platinum", () => me.QuickSpawnItem(me.GetItemSource_OpenItem(Id("ItemID", "PlatinumCoin")), Id("ItemID", "PlatinumCoin"), 10), Alive);
            // Whatever is paid comes back: the coins never go below what they were when this was turned on.
            Flag(MONEY, "unlimited_money", each: () =>
            {
                long now = Money(me);
                if (keptMoney < 0 || now > keptMoney) keptMoney = now;
                else if (now < keptMoney) SetMoney(me, keptMoney);
            }, switched: on => keptMoney = -1);
            Number(MONEY, "held_amount", Kind.Int, () => me.HeldItem.stack, v =>
            {
                Item it = me.HeldItem;
                it.stack = Math.Max(1, Math.Min(Math.Max(it.maxStack, 1), (int)v));
            }, HasHeld);
            Button(MONEY, "fill_stack", () => me.HeldItem.stack = Math.Max(me.HeldItem.stack, me.HeldItem.maxStack), HasHeld);
        }

        private static int Count(Player p, int type)
        {
            int n = 0;
            for (int i = 0; i < InventorySlots; i++)
                if (p.inventory[i] != null && p.inventory[i].type == type) n += p.inventory[i].stack;
            return n;
        }

        // Puts exactly this many of one item in the inventory: the coin slots first, then free slots.
        private static void SetCount(Player p, int type, int count)
        {
            if (type <= 0) return;
            for (int i = 0; i < InventorySlots; i++)
                if (p.inventory[i] != null && p.inventory[i].type == type) p.inventory[i].TurnToAir();
            int max = 0;
            for (int pass = 0; pass < 2 && count > 0; pass++)
                for (int i = pass == 0 ? FirstCoinSlot : 0; i < (pass == 0 ? FirstCoinSlot + CoinSlots : FirstCoinSlot) && count > 0; i++)
                {
                    Item it = p.inventory[i];
                    if (it == null || it.type != 0) continue;
                    it.SetDefaults(type);
                    if (max == 0) max = Math.Max(1, it.maxStack);
                    it.stack = Math.Min(count, max);
                    count -= it.stack;
                }
        }

        // All coins, in copper.
        private static long Money(Player p)
        {
            long total = 0, worth = 1;
            foreach (string c in coins)
            {
                total += Count(p, Id("ItemID", c)) * worth;
                worth *= 100;
            }
            return total;
        }

        private static void SetMoney(Player p, long copper)
        {
            long platinum = copper / 1000000;
            SetCount(p, Id("ItemID", "PlatinumCoin"), (int)Math.Min(int.MaxValue, platinum));
            SetCount(p, Id("ItemID", "GoldCoin"), (int)(copper / 10000 % 100));
            SetCount(p, Id("ItemID", "SilverCoin"), (int)(copper / 100 % 100));
            SetCount(p, Id("ItemID", "CopperCoin"), (int)(copper % 100));
        }
    }
}
