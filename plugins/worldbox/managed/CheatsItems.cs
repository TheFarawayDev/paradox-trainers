// Traits and equipment of the selected creatures, and what the game counts as discovered.
using System.Collections.Generic;

namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        private static readonly string[] bestGear = { "sword_adamantine", "helmet_adamantine", "armor_adamantine", "boots_adamantine", "ring_adamantine", "amulet_adamantine" };

        private static void RegisterItems()
        {
            Choice(ITEMS, "trait_choice");
            Button(ITEMS, "add_trait", () =>
            {
                ActorTrait t = Picked("trait_choice", AssetManager.traits.list);
                if (t == null) return;
                foreach (Actor a in Selected()) a.addTrait(t, true);
            }, HasUnit);
            Button(ITEMS, "remove_trait", () =>
            {
                ActorTrait t = Picked("trait_choice", AssetManager.traits.list);
                if (t == null) return;
                foreach (Actor a in Selected()) a.removeTrait(t);
            }, HasUnit);
            Button(ITEMS, "clear_traits", () =>
            {
                foreach (Actor a in Selected()) a.clearTraits();
            }, HasUnit);

            Choice(ITEMS, "item_choice");
            Button(ITEMS, "give_item", () =>
            {
                EquipmentAsset item = Picked("item_choice", AssetManager.items.list);
                if (item == null) return;
                int given = 0;
                foreach (Actor a in Selected())
                    if (Equip(a, item)) given++;
                if (given == 0) Tell("This creature cannot use items.", false);
            }, HasUnit);
            Button(ITEMS, "best_gear", () =>
            {
                int given = 0;
                foreach (Actor a in Selected())
                {
                    bool any = false;
                    foreach (string id in bestGear)
                    {
                        EquipmentAsset item = AssetManager.items.get(id);
                        if (item != null && Equip(a, item)) any = true;
                    }
                    if (any) given++;
                }
                if (given == 0) Tell("This creature cannot use items.", false);
            }, HasUnit);
            Button(ITEMS, "remove_gear", () =>
            {
                foreach (Actor a in Selected())
                {
                    if (a.equipment == null) continue;
                    foreach (string id in bestGear)
                    {
                        EquipmentAsset item = AssetManager.items.get(id);
                        if (item == null) continue;
                        ActorEquipmentSlot slot = a.equipment.getSlot(item.equipment_type);
                        if (slot != null && !slot.isEmpty()) slot.takeAwayItem();
                    }
                    a.setStatsDirty();
                }
            }, HasUnit);

            Switch(ITEMS, "unlock_traits", DebugOption.UnlockAllTraits);
            Switch(ITEMS, "unlock_equipment", DebugOption.UnlockAllEquipment);
            Switch(ITEMS, "unlock_genes", DebugOption.UnlockAllGenes);
            Switch(ITEMS, "unlock_creatures", DebugOption.UnlockAllActors);
            Switch(ITEMS, "unlock_plots", DebugOption.UnlockAllPlots);

            // What an achievement unlocks is open while this is on. The achievements themselves are not
            // touched: the game copies its own list to Steam each time it starts.
            Entry rewards = Flag(ITEMS, "achievement_rewards");
            new HeldAll<bool>(Rewards, o => ((BaseUnlockableAsset)o).unlocked_with_achievement,
                (o, v) => ((BaseUnlockableAsset)o).unlocked_with_achievement = v, () => rewards.On, v => false);
            new HeldAll<bool>(Rewards, o => ((BaseUnlockableAsset)o).needs_to_be_explored,
                (o, v) => ((BaseUnlockableAsset)o).needs_to_be_explored = v, () => rewards.On, v => false);
        }

        private static IEnumerable<object> Rewards()
        {
            foreach (Achievement a in AssetManager.achievements.list)
                if (a != null && a.unlock_assets != null)
                    foreach (BaseUnlockableAsset u in a.unlock_assets)
                        if (u != null) yield return u;
        }

        // As the game's own equipment editor does, without its divine mark.
        private static bool Equip(Actor a, EquipmentAsset item)
        {
            if (a.equipment == null || !a.canEditEquipment()) return false;
            Item made = World.world.items.generateItem(item, a.kingdom, null, 1, a, 0, true);
            if (made == null) return false;
            a.equipment.setItem(made, a);
            a.setStatsDirty();
            return true;
        }
    }
}
