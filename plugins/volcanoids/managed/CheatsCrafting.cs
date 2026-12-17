// Building, crafting and what can be crafted.
using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;

namespace ParadoxVolcanoids
{
    internal static partial class Cheats
    {
        private static Producer[] makers = new Producer[0];
        private static float makersSeen = -10;
        private static readonly HashSet<Producer> paid = new HashSet<Producer>();

        private static bool Ours(Component c)
        {
            TrainCrew owner = c.GetComponentInParent<TrainCrew>();
            return owner == null || !owner.IsAiOwned;
        }

        // A station starts as soon as it holds what its recipe needs, so it is told that it does. What it took
        // from storage before that comes back.
        private static void CraftForFree()
        {
            if (Time.unscaledTime - makersSeen > 1f || Time.unscaledTime < makersSeen)
            {
                makersSeen = Time.unscaledTime;
                makers = Every<Producer>().Where(Ours).ToArray();
                paid.RemoveWhere(p => p == null);
            }
            foreach (Producer p in makers)
            {
                if (p == null) continue;
                Recipe recipe = p.QueueSize != 0 ? p.ActiveRecipe : null;
                if (p is FactoryStation f)
                {
                    if (f.LoadedInputs == null)
                    {
                        paid.Remove(p);
                        if (recipe == null || f.Progress != 0f) continue;
                        Hidden.FactoryInputs.SetValue(f, recipe);
                        paid.Add(p);
                    }
                    else if (paid.Add(p)) Refund(f.GetPullInventory(), f.LoadedInputs, 1);
                }
                else if (p is Worktable w)
                {
                    if (recipe == null)
                    {
                        paid.Remove(p);
                        continue;
                    }
                    if (w.LoadedInputs != null && w.LoadedInputAmount > 0 && paid.Add(p) && w.TryGetUserInventory(out Inventory user))
                        Refund(user, w.LoadedInputs, w.LoadedInputAmount);
                    if (w.Progress != 0f || w.LoadedInputs != null && w.LoadedInputs != recipe && w.LoadedInputAmount > 0) continue;
                    Hidden.TableInputs.SetValue(w, recipe);
                    Hidden.TableInputAmount.SetValue(w, (bool)Hidden.TableManual.GetValue(w) ? 1 : Math.Min(Math.Max(1, recipe.Output.Item.MaxStack), w.QueueSize));
                    paid.Add(p);
                }
            }
        }

        private static void Refund(InventoryBase to, Recipe recipe, int times)
        {
            if (to == null || recipe == null) return;
            foreach (InventoryItem i in recipe.Inputs)
                if (i.Item != null) to.Add(null, i.Item, i.Stats, i.Amount * times, 0);
        }

        private static void RegisterCrafting()
        {
            Switch(ITEMS, "free_building", r => r.InfiniteBuilding, (r, v) => r.InfiniteBuilding = v);
            Flag(ITEMS, "free_crafting", null, CraftForFree, on =>
            {
                makersSeen = -10;
                paid.Clear();
            });
            Entry instant = Flag(ITEMS, "instant_crafting"), speed = Setting(ITEMS, "crafting_speed", 1);
            new Held<float>(Rules, o => ((DevSettings)o).ProductionMultiplier, (o, v) => ((DevSettings)o).ProductionMultiplier = v,
                () => instant.On || speed.Value != 1, v => instant.On ? 10000f : v * (float)speed.Value);
            Button(ITEMS, "unlock_recipes", () =>
            {
                RecipeUnlockGroup[] groups = RuntimeAssetDatabase.Get<RecipeUnlockGroup>().ToArray();
                foreach (ItemMemory m in Every<ItemMemory>())
                    foreach (RecipeUnlockGroup g in groups)
                        foreach (ItemDefinition i in g.Items)
                            if (i != null) m.AddKnownItem(i);
                Tell("Every recipe is unlocked.");
            });
        }
    }
}
