// Resources, weapons, the backpack and giving items.
using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        // Each one is a live number in the cheat file: res_ and the name the game knows the item by, in lowercase.
        private static readonly string[] resources =
        {
            "CoalOre", "CopperOre", "IronOre", "SulfurOre", "TitaniumOre", "CrystalOre", "DiamondOre",
            "CopperIngot", "IronIngot", "TitaniumIngot", "CrystalIngot", "DiamondIngot", "AlloyT1Ingot", "AlloyT2Ingot", "AlloyT3Ingot", "SulfurPowder", "BlackPowder",
            "CopperScrapMetal", "IronScrapMetal", "TitaniumScrapMetal",
            "CopperBolts", "CopperPlates", "CopperTubes", "CopperWire", "CopperRadiator", "CopperBulletCasings", "CopperGunComponents", "Dials", "Levers",
            "IronBolts", "IronPlates", "IronTubes", "IronGear", "IronFrame", "IronBulletCasings",
            "TitaniumBolts", "TitaniumPlates", "TitaniumTubes", "TitaniumBulletCasings",
            "ProductionT1_Pump", "ProductionT2_Hydraulics", "ProductionT3_Transmission", "RefineryT1_Shredder", "RefineryT2_Boiler", "RefineryT3_Furnace",
            "ResearchT1_Converter", "ResearchT2_Sensors", "ResearchT3_Analyzer",
            "Parts_DrillT2_Hardened", "Parts_DrillT3_Corundum", "Parts_DrillT4_Diamond", "Parts_HullT2_Reinforced", "Parts_HullT3_Steel", "Parts_HullT4_Titanium",
            "Parts_TracksT2_Modified", "Parts_TracksT3_Improved", "Parts_TracksT4_Advanced",
        };

        private static InventoryBase Store()
        {
            InventoryAggregate cargo = Cargo;
            return cargo == null || Host.Find("resources_where").Picked == Host.Key32("backpack") ? (InventoryBase)pack : cargo;
        }

        private static void SetAmount(ItemDefinition item, int want)
        {
            InventoryBase store = Store();
            int change = want - store.GetAmount(item, int.MaxValue);
            if (change < 0) store.Remove(null, item, -change, 0);
            else if (change > 0 && store.Add(null, item, PropertySetReader.EmptySet, change, 0) < change)
                Tell("There is no room for more " + item.Name + ".", false);
        }

        // The resource picked in the list, or nothing yet.
        private static ItemDefinition Chosen()
        {
            uint picked = Host.Find("res_choice").Picked;
            string name = picked == 0 ? null : resources.FirstOrDefault(r => Host.Key32(r) == picked);
            return name != null ? Item(name) : null;
        }

        private static void RegisterMoney()
        {
            Choice(MONEY, "resources_where");
            // The ones used most have a row of their own; the list reaches all of them.
            foreach (string name in new[] { "CoalOre", "CopperIngot", "IronIngot", "TitaniumIngot", "CrystalIngot", "DiamondIngot", "AlloyT1Ingot", "AlloyT2Ingot", "AlloyT3Ingot", "BlackPowder" })
                Number(MONEY, "res_" + name.ToLowerInvariant(), Kind.Int, () => Store().GetAmount(Item(name), int.MaxValue), v => SetAmount(Item(name), (int)Math.Max(0, v)),
                    () => pack != null && Item(name) != null);
            Choice(MONEY, "res_choice");
            Number(MONEY, "res_amount", Kind.Int, () => Store().GetAmount(Chosen(), int.MaxValue), v => SetAmount(Chosen(), (int)Math.Max(0, v)),
                () => pack != null && Chosen() != null);
            Button(MONEY, "fill_resources", () =>
            {
                foreach (string r in resources)
                {
                    ItemDefinition d = Item(r);
                    if (d != null && Store().GetAmount(d, d.MaxStack) < d.MaxStack) SetAmount(d, d.MaxStack);
                }
            }, () => pack != null);
        }

        // ------------------------------------------------------------ the weapon in the player's hands
        private static WeaponStatsModification tuning;
        private static Entry damage, fireRate, oneHit, noRecoil, accurate;

        private static bool Tuned() =>
            oneHit.On || noRecoil.On || accurate.On || damage.Value != 1 || fireRate.Value != 1;

        // Every weapon reads its numbers through a list of changes (the game uses it for attachments), so one
        // more on the weapon in hand changes the player's shots and nobody else's.
        private sealed class WeaponTuning : Keep
        {
            private Weapon weapon;

            protected override void Apply()
            {
                Weapon now = Tuned() ? Gun : null;
                if (now != weapon || weapon != null && tuning == null)
                {
                    Undo();
                    if (now == null) return;
                    weapon = now;
                    tuning = now.gameObject.AddComponent<WeaponStatsModification>();
                    var list = ((WeaponModification[])Hidden.WeaponModifications.GetValue(now) ?? new WeaponModification[0]).ToList();
                    list.Add(tuning);
                    Hidden.WeaponModifications.SetValue(now, list.ToArray());
                }
                if (weapon == null) return;
                tuning.DamageMultiplier = oneHit.On ? 100000f : (float)damage.Value;
                tuning.RateOfFireMultiplier = (float)fireRate.Value;
                tuning.RecoilVerticalMultiplier = tuning.RecoilHorizontalMultipler = tuning.RecoilFirstShotMultiplier = noRecoil.On ? 0f : 1f;
                tuning.SpreadMultiplier = tuning.HipConeMultiplier = tuning.AimConeMultiplier = accurate.On ? 0f : 1f;
            }

            protected override void Undo()
            {
                if (weapon != null)
                {
                    var list = (WeaponModification[])Hidden.WeaponModifications.GetValue(weapon);
                    if (list != null) Hidden.WeaponModifications.SetValue(weapon, list.Where(m => m != null && m != tuning).ToArray());
                }
                if (tuning != null) UnityEngine.Object.Destroy(tuning);
                weapon = null;
                tuning = null;
            }
        }

        private static WeaponMining Pick()
        {
            WeaponMining m = tool != null ? tool.GetComponentInChildren<WeaponMining>() : null;
            return m != null ? m : null;
        }

        private static void FillStacks(Inventory i)
        {
            if (i == null) return;
            for (int n = 0; n < i.SlotCount; n++)
            {
                InventoryItem s = i.GetSlot(n);
                if (s.Item == null || s.Amount < 1 || s.Amount >= s.Item.MaxStack) continue;
                s.Amount = s.Item.MaxStack;
                i.SetSlot(n, s);
            }
        }

        private static void RegisterItems()
        {
            Switch(ITEMS, "infinite_ammo", r => r.InfiniteAmmo, (r, v) => r.InfiniteAmmo = v);
            Flag(ITEMS, "no_reload", null, () =>
            {
                var r = Gun != null ? Gun.Reloader as WeaponReloaderDefault : null;
                if (r != null && !r.IsReloading && r.LoadedAmmoItem != null && r.LoadedAmmoAmount < r.AmmoCapacity) r.SetLoadedAmmo(r.LoadedAmmoItem, r.AmmoCapacity);
            });
            oneHit = Flag(ITEMS, "one_hit_kills");
            noRecoil = Flag(ITEMS, "no_recoil");
            accurate = Flag(ITEMS, "perfect_accuracy");
            damage = Setting(ITEMS, "weapon_damage", 1);
            fireRate = Setting(ITEMS, "fire_rate", 1);
            new WeaponTuning();

            Times(ITEMS, "mining_speed", Pick, m => m.MiningAmount, (m, v) => m.MiningAmount = v);
            Times(ITEMS, "mining_yield", Pick, m => m.MiningEfficiency, (m, v) => m.MiningEfficiency = v);
            Entry hack = Flag(ITEMS, "instant_hacking");
            new Held<float>(Rules, o => ((DevSettings)o).HackSpeed, (o, v) => ((DevSettings)o).HackSpeed = v, () => hack.On, v => 1000f);
            Entry size = Setting(ITEMS, "inventory_size", 1, Kind.Int);
            new Held<int>(Rules, o => ((DevSettings)o).InventorySizeMultiplier, (o, v) => ((DevSettings)o).InventorySizeMultiplier = v, () => size.Value > 1, v => v * (int)size.Value);
            Button(ITEMS, "fill_backpack", () => FillStacks(pack), () => pack != null);
            Button(ITEMS, "fill_storage", () =>
            {
                foreach (Inventory i in ship.GetComponentsInChildren<Inventory>(true)) FillStacks(i);
            }, HasShip);

            Setting(ITEMS, "give_amount", 1, Kind.Int);
            Choice(ITEMS, "item_choice");
            Button(ITEMS, "give_item", () =>
            {
                ItemDefinition d = Picked("item_choice");
                if (d == null) return;
                int want = (int)Math.Max(1, Math.Min(100000, Host.Find("give_amount").Value));
                int got = Give(d, want, false);
                Tell(got == want ? "You got " + d.Name + " x" + got + "." : got > 0 ? "There was only room for " + got + "." : "There is no room for that.", got > 0);
            }, () => pack != null);
        }
    }
}
