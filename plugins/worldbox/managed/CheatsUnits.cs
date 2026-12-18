// Every creature in the world.
namespace ParadoxWorldBox
{
    internal static partial class Cheats
    {
        private static readonly string[] sicknesses = { "plague", "infected", "mush_spores", "tumor_infection" };

        private static void RegisterUnits()
        {
            Switch(UNITS, "no_damage", DebugOption.IgnoreDamage);
            Flag(UNITS, "nobody_starves", run: () =>
            {
                if (!Host.Every(4)) return;
                foreach (Actor a in Everyone())
                    if (a.getNutrition() < a.getMaxNutrition() / 2) a.setNutrition(a.getMaxNutrition());
            });
            Switch(UNITS, "fast_creatures", DebugOption.UnitsAlwaysFast);
            Switch(UNITS, "hold_to_spawn", DebugOption.FastSpawn);
            Switch(UNITS, "spawn_ten", DebugOption.UltraFastSpawn);
            Button(UNITS, "heal_everyone", () =>
            {
                foreach (Actor a in Everyone())
                    if (a.getHealth() < a.getMaxHealth()) a.setHealth(a.getMaxHealth());
            });
            Button(UNITS, "cure_everyone", () =>
            {
                int n = 0;
                foreach (Actor a in Everyone())
                    foreach (string s in sicknesses)
                        if (a.hasTrait(s))
                        {
                            a.removeTrait(s);
                            n++;
                        }
                Tell(n == 0 ? "Nobody was sick." : "Cured " + n + (n == 1 ? " sickness." : " sicknesses."));
            });
            Button(UNITS, "everyone_happy", () =>
            {
                foreach (Actor a in Everyone()) a.setMaxHappiness();
            });
        }
    }
}
