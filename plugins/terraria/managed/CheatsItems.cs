// Items: giving them, keeping them, and the item in hand.
using System;
using System.Collections.Generic;
using Terraria;
using Terraria.GameContent.Creative;

namespace ParadoxTerraria
{
    internal static partial class Cheats
    {
        // The best modifiers, tried in this order until one fits the item (Terraria.ID.PrefixID).
        private static readonly string[] bestPrefixes = { "Legendary", "Unreal", "Mythical", "Ruthless", "Godly", "Menacing", "Warding", "Light" };

        private static readonly int[] lastType = new int[InventorySlots], lastStack = new int[InventorySlots];

        private static void RegisterItems()
        {
            Choice(ITEMS, "item_choice");
            Entry amount = Setting(ITEMS, "item_amount", 1, Kind.Int);
            Button(ITEMS, "give_item", () =>
            {
                int type = Picked("item_choice", "ItemID");
                if (type <= 0) return;
                int n = Math.Max(1, Math.Min(9999, (int)amount.Value));
                me.QuickSpawnItem(me.GetItemSource_OpenItem(type), type, n);
            }, Alive);
            Button(ITEMS, "best_modifier", () =>
            {
                Item it = me.HeldItem;
                foreach (string name in bestPrefixes)
                {
                    int p = Id("PrefixID", name);
                    if (p > 0 && it.Prefix(p))
                    {
                        Tell("The item in your hand is now " + name + ".");
                        return;
                    }
                }
                Tell("No modifier fits the item in your hand.", false);
            }, HasHeld);

            Flag(ITEMS, "unlimited_ammo", each: () => Refill(me, true), switched: on => Forget());
            Flag(ITEMS, "unlimited_items", each: () => Refill(me, false), switched: on => Forget());
            Entry auto = Flag(ITEMS, "auto_swing");
            new Held<bool>(() => HasHeld() ? me.HeldItem : null, o => ((Item)o).autoReuse, (o, v) => ((Item)o).autoReuse = v, () => auto.On, v => true);
            Entry fast = Flag(ITEMS, "fast_use");
            new Held<int>(() => HasHeld() ? me.HeldItem : null, o => ((Item)o).useTime, (o, v) => ((Item)o).useTime = v, () => fast.On, v => Math.Max(2, v / 3));
            new Held<int>(() => HasHeld() ? me.HeldItem : null, o => ((Item)o).useAnimation, (o, v) => ((Item)o).useAnimation = v, () => fast.On,
                v => Math.Max(2, v / 3));

            // Journey mode: every item researched, so each can be made as often as you like.
            Button(ITEMS, "research_all", () =>
            {
                Load("ItemID");
                int done = 0;
                var seen = new HashSet<int>();
                foreach (int type in names["ItemID"].Values)
                {
                    if (type <= 0 || !seen.Add(type)) continue;
                    if (!CreativeItemSacrificesCatalog.Instance.TryGetSacrificeCountCapToUnlockInfiniteItems(type, out int needed)) continue;
                    int have = Main.LocalPlayerCreativeTracker.ItemSacrifices.GetSacrificeCount(type);
                    if (have >= needed) continue;
                    Main.LocalPlayerCreativeTracker.ItemSacrifices.RegisterItemSacrifice(type, needed - have);
                    done++;
                }
                Tell(done == 1 ? "1 item researched." : done + " items researched.");
            }, () => me != null && me.difficulty == 3);

            Choice(ITEMS, "buff_choice");
            Entry minutes = Setting(ITEMS, "buff_minutes", 10, Kind.Int);
            Button(ITEMS, "add_buff", () =>
            {
                int type = Picked("buff_choice", "BuffID");
                if (type <= 0) return;
                me.AddBuff(type, Math.Max(1, Math.Min(600, (int)minutes.Value)) * 60 * 60);
            }, Alive);
            Button(ITEMS, "clear_buffs", () =>
            {
                for (int i = me.buffType.Length - 1; i >= 0; i--)
                    if (me.buffType[i] > 0) me.DelBuff(i);
            }, Alive);
        }

        private static void Forget()
        {
            for (int i = 0; i < InventorySlots; i++) lastType[i] = lastStack[i] = 0;
        }

        // Puts back what was used up since the last update: ammo, or every item but coins. A slot that
        // was emptied comes back only while the player is using an item, so moving a whole stack away
        // still works.
        private static void Refill(Player p, bool ammoOnly)
        {
            bool using_ = p.itemAnimation > 0 || p.itemTime > 0;
            for (int i = 0; i < InventorySlots; i++)
            {
                Item it = p.inventory[i];
                if (it == null) continue;
                bool coin = i >= FirstCoinSlot && i < FirstCoinSlot + CoinSlots;
                if (lastType[i] > 0 && !coin)
                {
                    if (it.type == lastType[i] && it.stack < lastStack[i]) it.stack = lastStack[i];
                    else if (it.type == 0 && using_ && (ammoOnly || i == p.selectedItem || i >= FirstCoinSlot + CoinSlots))
                    {
                        it.SetDefaults(lastType[i]);
                        it.stack = lastStack[i];
                    }
                }
                bool keep = it.type > 0 && !coin && (!ammoOnly || it.ammo > 0 && !IsCoin(it.type));
                lastType[i] = keep ? it.type : 0;
                lastStack[i] = keep ? it.stack : 0;
            }
        }

        private static bool IsCoin(int type)
        {
            foreach (string c in coins)
                if (Id("ItemID", c) == type) return true;
            return false;
        }
    }
}
