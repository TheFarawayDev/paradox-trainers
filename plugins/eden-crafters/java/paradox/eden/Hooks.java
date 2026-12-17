package paradox.eden;

import java.lang.reflect.Field;
import java.util.Map;
import java.util.WeakHashMap;

// What the changed methods of the game ask, each at its very start. With every switch off they answer
// "go on" at once, and the game does what it always did. Nothing here may ever throw.
public final class Hooks {
    private Hooks() {
    }

    // Set by Cheats on the game's main thread, read wherever the game runs.
    static volatile Object me;
    static volatile Class<?> player, vehicle;
    static Field owner, producing, amount, typeId, slots, slotsIn, conveyor, roadType, conveyorNormal;
    static volatile boolean noDamage, noHeat, noRadiation, air, suitPower, vehiclePower, freeBuilding, freeCrafting, keepConsumables,
        keepMaterials, allUnlocked, allPlanets, bigStacks, conveyorsChanged;
    static volatile int stack = 100;
    static volatile float crafting = 1, machines = 1, miners = 1, conveyors = 1, greening = 1;
    static volatile Runnable beforeMoving;

    private static Object ownerOf(Object container) {
        try {
            return owner.get(container);
        } catch (Exception e) {
            return null;
        }
    }

    private static boolean mine(Object container) {
        Object m = me;
        return m != null && ownerOf(container) == m;
    }

    private static boolean machine(Object container) {
        Object o = ownerOf(container);
        Class<?> p = player;
        return o != null && p != null && !p.isInstance(o);
    }

    // ---------------------------------------------------------------------------------- the player

    public static boolean damage(Object self, Object attack, Object by, float amount, Object at, float left) {
        return noDamage && self == me;
    }

    public static boolean heat(Object world, float x, float y, float z, Object who) {
        return noHeat && who != null && who == me;
    }

    public static float comfortable() {
        return 20f;
    }

    public static boolean radiation(float x, float z, Object who) {
        return noRadiation && who != null && who == me;
    }

    public static boolean air(Object container, float amount) {
        return air && mine(container);
    }

    public static boolean power(Object container, float amount) {
        if (!suitPower && !vehiclePower) return false;
        Object o = ownerOf(container);
        Class<?> v = vehicle;
        return o != null && (suitPower && o == me || vehiclePower && v != null && v.isInstance(o));
    }

    public static void moving(Object input) {
        Runnable r = beforeMoving;
        if (r == null) return;
        try {
            r.run();
        } catch (Throwable t) {
            beforeMoving = null;
        }
    }

    // ------------------------------------------------------------------------ building and crafting

    public static boolean canPay(Object container, int times, Object cost, boolean say) {
        return freeBuilding && mine(container);
    }

    public static boolean pay(Object who, int times, Object cost) {
        return freeBuilding && who != null && who == me;
    }

    public static boolean canCraft(Object container, Object item) {
        return freeCrafting && mine(container);
    }

    public static boolean craft(Object who, int item) {
        if (!freeCrafting || who == null || who != me) return false;
        try {
            return Cheats.give(item, 1);
        } catch (Throwable t) {
            return false;
        }
    }

    public static boolean consume(Object who, int slot) {
        return keepConsumables && who != null && who == me;
    }

    public static boolean stacks(Object container) {
        return bigStacks;
    }

    public static int stackSize() {
        return stack;
    }

    // ------------------------------------------------------------------------------------ machines

    // Work left goes down by the time passed; one thing is made per step, so what is left over must not pile up.
    private static float faster(Object container, float time, float times) {
        if (times == 1f) return time;
        try {
            if (producing.getFloat(container) < 0) producing.setFloat(container, 0f);
        } catch (Exception e) {
            return time;
        }
        return time * times;
    }

    public static float craftTime(Object container, float time, Object item) {
        if (crafting == 1f && machines == 1f) return time;
        return faster(container, time, mine(container) ? crafting : machine(container) ? machines : 1f);
    }

    public static float produceTime(Object container, float time, Object from, Object to, boolean anyKind) {
        return machines != 1f && machine(container) ? faster(container, time, machines) : time;
    }

    public static float mineTime(Object container, float time, Object item) {
        return miners != 1f && machine(container) ? faster(container, time, miners) : time;
    }

    public static boolean payMachine(Object container, Object cost, int times, boolean say) {
        return keepMaterials && machine(container);
    }

    private static final Map<Object, int[]> before = new WeakHashMap<>();

    // A machine that turns one thing into another takes it straight from its slot: put back what went
    // since the last look.
    public static void keep(Object container, float time, Object from, Object to, boolean anyKind) {
        if (!keepMaterials || !machine(container)) return;
        try {
            int[] n = (int[]) amount.get(container), t = (int[]) typeId.get(container);
            int end = Math.min(slots.getInt(container), n.length), start = Math.max(0, end - slotsIn.getInt(container));
            synchronized (before) {
                int[] was = before.get(container);
                if (was != null && was.length == 2 * (end - start)) {
                    for (int i = start; i < end; i++) {
                        int k = 2 * (i - start);
                        if (was[k] - n[i] != 1 || t[i] != was[k + 1] && n[i] > 0) continue;
                        n[i]++;
                        t[i] = was[k + 1];
                    }
                } else was = new int[2 * (end - start)];
                for (int i = start; i < end; i++) {
                    was[2 * (i - start)] = n[i];
                    was[2 * (i - start) + 1] = t[i];
                }
                before.put(container, was);
            }
        } catch (Exception e) {
            keepMaterials = false;
        }
    }

    static void forgetMaterials() {
        synchronized (before) {
            before.clear();
        }
    }

    public static void road(Object road) {
        if (conveyors == 1f && !conveyorsChanged) return;
        try {
            Object kind = roadType.get(road);
            if (kind != null) conveyor.setFloat(road, conveyorNormal.getFloat(kind) * conveyors);
        } catch (Exception e) {
            conveyorsChanged = false;
            conveyors = 1f;
        }
    }

    // ------------------------------------------------------------------------------- the planet

    public static int green(Object world, float x, float z, float most, int by) {
        return greening == 1f ? by : Math.max(1, Math.min(255, Math.round(by * greening)));
    }

    private static final ThreadLocal<Boolean> repeating = new ThreadLocal<>();

    private interface Again {
        void run() throws Exception;
    }

    private static void repeat(Again a) {
        if (repeating.get() != null) return;
        repeating.set(true);
        try {
            for (int i = Math.round(greening) - 1; i > 0; i--) a.run();
        } catch (Exception e) {
            greening = 1f;
        } finally {
            repeating.remove();
        }
    }

    public static void climate(Object world, float x, float z, float most, Object biome) {
        if (greening > 1f) repeat(() -> Game.improveClimate.invoke(world, x, z, most, biome));
    }

    public static void water(Object world, float x, float z, float most) {
        if (greening > 1f) repeat(() -> Game.cleanWater.invoke(world, x, z, most));
    }

    // ------------------------------------------------------------------------------------ progress

    public static boolean unlocked(Object self, Object what) {
        return allUnlocked;
    }

    public static boolean planet(int id) {
        return allPlanets;
    }
}
