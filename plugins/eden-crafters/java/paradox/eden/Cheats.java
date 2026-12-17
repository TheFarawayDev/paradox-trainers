package paradox.eden;

import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Collection;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.DoubleConsumer;
import java.util.function.DoubleSupplier;

// What each cheat does. Ids match games/eden-crafters/trainer.json (the test eden_crafters_ids compares
// both). What a guest in someone else's game cannot change is there for the host alone.
final class Cheats {
    private Cheats() {
    }

    private static final int PLAYER = 0, MONEY = 1, ITEMS = 2, UNITS = 3, WORLD = 4, GAME = 5;

    // The materials with a number of their own, by the names the game gives them.
    static final String[] MATERIALS = {
        "Iron Ore", "Copper Ore", "Quartz", "Cobalt Ore", "Sulfur Ore", "Uranium Ore", "Osmium Ore", "Gold Ore", "Amethyst Ore", "Diamond Ore",
        "Sapphire Ore", "Ruby Ore", "Emerald Ore", "Coal", "Phosphorus", "Graphene", "Basalt", "Rock", "Wood", "Organic",
        "Iron Ingot", "Iron Plate", "Iron Rod", "Copper Ingot", "Copper Plate", "Gold Ingot", "Osmium Ingot", "Cement", "Silica", "Rubber", "Glass Pane", "Circuit Board",
    };

    private static Object me, world, bag, info, events, progress;
    private static boolean host;

    // ------------------------------------------------------------------------------- registering

    private static boolean all(Object... needed) {
        for (Object o : needed) if (o == null) return false;
        return true;
    }

    // Nothing is offered that this version of the game lacks: a value that is gone or a hook that is not in place.
    private static Host.Entry usable(Host.Entry e, boolean there, BooleanSupplier when, String... hooks) {
        for (String h : hooks) there &= !Game.missing.contains(h);
        e.when = !there ? () -> false : when;
        return e;
    }

    private static final BooleanSupplier HOST = () -> host;

    private static void flag(int list, String id, boolean there, BooleanSupplier when, Consumer<Boolean> switched, Runnable run, String... hooks) {
        Host.Entry e = usable(Host.add(list, id, Host.Kind.FLAG), there, when, hooks);
        e.switched = switched;
        e.run = run;
    }

    private static void button(int list, String id, boolean there, BooleanSupplier when, Runnable run) {
        usable(Host.add(list, id, Host.Kind.BUTTON), there, when).run = run;
    }

    private static void number(int list, String id, Host.Kind kind, boolean there, BooleanSupplier when, DoubleSupplier get, DoubleConsumer set) {
        Host.Entry e = usable(Host.add(list, id, kind), there, when);
        e.get = get;
        e.set = set;
    }

    // A number that is not in the game: how many times faster, how many at once.
    private static Host.Entry setting(int list, String id, Host.Kind kind, double normal, boolean there, BooleanSupplier when, DoubleConsumer set, String... hooks) {
        Host.Entry e = usable(Host.add(list, id, kind), there, when, hooks);
        e.normal = e.value = normal;
        e.set = set;
        return e;
    }

    private static void times(int list, String id, boolean there, BooleanSupplier when, DoubleConsumer set, String... hooks) {
        setting(list, id, Host.Kind.FLOAT, 1, there, when, set, hooks);
    }

    private static void choice(int list, String id, boolean there, BooleanSupplier when) {
        usable(Host.add(list, id, Host.Kind.CHOICE), there, when);
    }

    static void tell(String text) {
        try {
            Game.call(bag, "message", text);
        } catch (RuntimeException e) {
            // no line on the screen then
        }
    }

    // ------------------------------------------------------------------------------------ the game

    // Looks at the game anew; false while no world is being played.
    static boolean look() {
        me = Game.get(null, Game.me);
        world = Game.get(null, Game.here);
        bag = me == null ? null : Game.get(me, Game.bag);
        info = me == null ? null : Game.get(me, Game.info);
        events = world == null ? null : Game.get(world, "eventManager");
        progress = events == null ? null : Game.get(events, "worldData");
        int travelling = (Integer) Game.get(null, Game.named(Game.planets, "travelling"));
        boolean there = all(bag, info, progress) && Game.get(bag, "typeId") != null && !(Boolean) Game.get(world, "isDisposed") && (travelling <= 0 || travelling > 3);
        Hooks.me = there ? me : null;
        host = there && (Boolean) Game.get(null, Game.hosting);
        if (!there) walked = jumped = Float.NaN;
        return there;
    }

    private static float[] at() {
        return Game.xyz(Game.get(me, Game.place));
    }

    // Far away the game knows the ground only roughly, or not at all; it lifts whoever ends up below it.
    private static double ground(double x, double z) {
        try {
            return ((Number) Game.call(world, "getMaxHauteurAt", (float) x, (float) z)).doubleValue();
        } catch (RuntimeException e) {
            return at()[1];
        }
    }

    private static float[] left;

    // The way the game's own teleport does it: the next step of the world moves the player there.
    private static void go(double x, double y, double z) {
        left = at();
        Game.set(me, Game.moveTo, Game.vector(x, y, z));
    }

    private static void goToGround(double x, double y, double z) {
        go(x, Math.max(y, ground(x, z)) + 2, z);
    }

    private static double world(String name) {
        return ((double[]) Game.get(Game.get(events, "globalEventData"), "floats"))[(int) Game.number(events, name)];
    }

    // The host's copy tells every guest.
    private static void world(String name, double v) {
        Game.call(events, "setGlobalFloat", name, v);
    }

    // ----------------------------------------------------------------------------------- the items

    private interface Slot {
        void at(int slot, int type, int amount);
    }

    private static void slots(Slot s) {
        int[] type = (int[]) Game.get(bag, "typeId"), amount = (int[]) Game.get(bag, "amount");
        int end = Math.min((int) Game.number(bag, "nbSlots"), type.length);
        for (int i = Math.max(0, end - (int) Game.number(bag, "nbSlotsIn")); i < end; i++) s.at(i, type[i], amount[i]);
    }

    private static int count(int item) {
        int[] n = new int[1];
        slots((slot, type, amount) -> n[0] += type == item ? amount : 0);
        return n[0];
    }

    // Asks the way the game itself does, so the host and every guest see the same bag.
    static boolean give(int item, int amount) {
        if (item == 0 || me == null || amount <= 0) return false;
        Game.invoke(Game.receive, null, me, me, item, amount);
        return true;
    }

    private static void have(int item, int wanted) {
        int now = count(item);
        if (wanted > now) give(item, wanted - now);
        int[] over = {now - Math.max(0, wanted)};
        List<int[]> take = new ArrayList<>();
        slots((slot, type, amount) -> {
            if (type != item || over[0] <= 0 || amount <= 0) return;
            int n = Math.min(amount, over[0]);
            over[0] -= n;
            take.add(new int[] {slot, n});
        });
        for (int[] t : take) Game.invoke(Game.remove, null, me, t[0], t[1]);
    }

    private static void giveChosen(String choice, String what) {
        int key = Host.find(choice).picked();
        String name = key == 0 ? null : Game.chosen(key);
        if (name == null) {
            tell(key == 0 ? "Pick " + what + " in Paradox first." : "The game does not have that item.");
            return;
        }
        int item = Game.item(name), before = count(item), n = (int) Math.max(1, Host.find("give_amount").value);
        give(item, n);
        if (host && count(item) == before) tell("There is no room in your inventory.");
    }

    private static void fillStacks() {
        int most = (Integer) Game.call(bag, "getMaxPerSlot");
        Map<Integer, Integer> missing = new HashMap<>();
        slots((slot, type, amount) -> {
            if (type != 0 && amount > 0 && amount < most) missing.merge(type, most - amount, Integer::sum);
        });
        missing.forEach((type, n) -> {
            Object item = Game.invoke(Game.itemById, null, type);
            if (item != null && (Boolean) Game.get(item, Game.stackable)) give(type, n);
        });
    }

    // ---------------------------------------------------------------------------------- moving around

    private static double run = 1, leap = 1;
    private static float walked = Float.NaN, jumped = Float.NaN;
    private static boolean flew;

    private static float faster(Field f, double times, float last) {
        float now = (float) Game.number(me, f);
        if (now == last) return last;     // the game has not set it anew, so it still is what it should be
        float v = (float) (now * times);
        if (v != now) Game.number(me, f, v);
        return times == 1 ? Float.NaN : v;
    }

    // Right before the game reads the keys and moves the player.
    private static void beforeMoving() {
        if (me == null || Hooks.me != me) return;
        if (Game.walk != null) walked = faster(Game.walk, run, walked);
        if (Game.jump != null) jumped = faster(Game.jump, leap, jumped);
        boolean fly = Host.on("fly");
        if (fly || flew) Game.set(null, Game.flying, fly);
        flew = fly;
    }

    private static Object ridden() {
        return Game.vehicle == null ? null : Game.invoke(Game.vehicle, me);
    }

    private static List<Object> vehicles() {
        List<Object> out = new ArrayList<>();
        Object entities = Game.get(world, "entityManager");
        for (Object o : (Iterable<?>) Game.invoke(Game.each, Game.get(entities, "managedEntities")))
            if (Hooks.vehicle.isInstance(o) && !(Boolean) Game.get(o, Game.gone)) out.add(o);
        return out;
    }

    private static double far(float[] a, float[] b) {
        return Math.pow(a[0] - b[0], 2) + Math.pow(a[1] - b[1], 2) + Math.pow(a[2] - b[2], 2);
    }

    private static Object nearestVehicle() {
        Object best = null, ridden = ridden();
        double least = Double.MAX_VALUE;
        for (Object v : vehicles()) {
            double d = far(at(), Game.xyz(Game.get(v, Game.place)));
            if (v == ridden || d >= least) continue;
            least = d;
            best = v;
        }
        return best;
    }

    private static Object tuned;
    private static final Map<Field, double[]> tunedFrom = new HashMap<>();   // normal, set
    private static double vehicleTimes = 1;

    private static void tune() {
        Object v = vehicleTimes == 1 ? null : ridden();
        if (tuned != null && tuned != v) {
            for (Map.Entry<Field, double[]> e : tunedFrom.entrySet())
                if ((float) Game.number(tuned, e.getKey()) == (float) e.getValue()[1]) Game.number(tuned, e.getKey(), e.getValue()[0]);
            tunedFrom.clear();
        }
        tuned = v;
        if (v == null) return;
        for (Field f : Game.topSpeeds) {
            if (!f.getDeclaringClass().isInstance(v)) continue;
            double now = Game.number(v, f);
            double[] was = tunedFrom.get(f);
            if (was == null || (float) now != (float) was[1]) was = new double[] {now, now};
            was[1] = was[0] * vehicleTimes;
            tunedFrom.put(f, was);
            Game.number(v, f, was[1]);
        }
    }

    // ------------------------------------------------------------------------------- power and water

    // needs electricity, needs water, makes by day, makes by night
    private static final String[] MADE = {"requiresElectricity", "requiresWater", "productionDay", "productionNight"};
    private static final Map<Object, double[][]> machineNormal = new IdentityHashMap<>();
    private static double powerTimes = 1, waterTimes = 1;
    private static boolean powerFree, waterFree, machinesChanged;

    private static void machines() {
        if (!machinesChanged && !powerFree && !waterFree && powerTimes == 1 && waterTimes == 1) return;
        machinesChanged = true;
        for (Object d : Game.made()) {
            boolean power = Game.number(d, "producesElectricity") != 0, water = Game.number(d, "producesWater") != 0;
            double more = power ? powerTimes : water ? waterTimes : 1;
            double[] times = {powerFree ? 0 : 1, waterFree ? 0 : 1, more, more};
            double[][] was = machineNormal.computeIfAbsent(d, k -> new double[4][]);
            for (int i = 0; i < 4; i++) {
                double now = Game.number(d, MADE[i]);
                // The game may have set it anew, for another planet.
                if (was[i] == null || (float) now != (float) was[i][1]) was[i] = new double[] {now, now};
                if ((float) (was[i][0] * times[i]) == (float) now) continue;
                Game.number(d, MADE[i], was[i][0] * times[i]);
                was[i][1] = Game.number(d, MADE[i]);
            }
        }
    }

    // ------------------------------------------------------------------------------------- the planet

    private static double clockNormal = Double.NaN, clockTimes = 1;
    private static boolean clockStopped;

    private static void clock() {
        double now = world("idTIMESPEED");
        if (!clockStopped && clockTimes == 1) {
            if (!Double.isNaN(clockNormal)) world("&timespeed", clockNormal);
            clockNormal = Double.NaN;
            return;
        }
        if (Double.isNaN(clockNormal)) clockNormal = now > 0 ? now : 1 / 60.0;
        double want = clockStopped ? 0 : clockNormal * clockTimes;
        if (Math.abs(now - want) > 1e-6) world("&timespeed", want);
    }

    private static void hour(double h) {
        double now = world("idTIME");
        world("&time", Math.floor(now / 24) * 24 + h);
    }

    private static final int REACH = 320;

    private interface Spot {
        void at(float x, float z);
    }

    private static void around(int step, Spot s) {
        float[] p = at();
        for (int dx = -REACH; dx <= REACH; dx += step)
            for (int dz = -REACH; dz <= REACH; dz += step)
                if (dx * dx + dz * dz <= REACH * REACH) s.at(p[0] + dx, p[2] + dz);
    }

    private static void statistic(String id, int which) {
        number(WORLD, id, Host.Kind.INT, true, HOST, () -> ((int[]) Game.get(progress, "terrainStats"))[which], v -> ((int[]) Game.get(progress, "terrainStats"))[which] = (int) v);
    }

    private static void progress(String id, String name, Host.Kind kind, double scale) {
        number(WORLD, id, kind, Game.infoClass != null && Game.named(Game.infoClass, name) != null, HOST, () -> Game.number(progress, name) * scale, v -> Game.number(progress, name, v / scale));
    }

    private static final double DISASTER_PACE = 70, NO_DISASTER = 70800;

    private static void unlockForGood() {
        for (Object item : Game.items())
            for (Field f : new Field[] {Game.neededBy, Game.milestoneOf}) {
                Object m = Game.get(item, f);
                if (m == null) continue;
                for (int i = (int) Game.number(m, Game.milestoneSize) - 1; i >= 0; i--) Game.invoke(Game.milestoneSet, m, i, progress);
            }
        tell("Everything is unlocked.");
    }

    @SuppressWarnings("unchecked")
    private static void revealOres() {
        Collection<Object> known = (Collection<Object>) Game.get(progress, "discoveredOres");
        int n = 0;
        for (Object o : new ArrayList<>((Collection<Object>) Game.get(Game.get(world, "entityManager"), "ores"))) {
            Object id = Game.get(o, "idCreator");
            if (known.contains(id)) continue;
            known.add(id);
            n++;
        }
        tell(n > 0 ? "Ore deposits added to your map: " + n : "There are no new ore deposits to show.");
    }

    // ------------------------------------------------------------------------------------- the list

    static void register() {
        Hooks.beforeMoving = Cheats::beforeMoving;
        player();
        money();
        items();
        units();
        planet();
        game();
    }

    private static void player() {
        boolean life = Game.life != null, jump = Game.moveTo != null;
        flag(PLAYER, "no_damage", true, null, on -> Hooks.noDamage = on, null, "damage");
        flag(PLAYER, "full_health", life, null, null, () -> {
            if (Game.number(me, Game.life) < 100) Game.number(me, Game.life, 100);
        });
        number(PLAYER, "health", Host.Kind.FLOAT, life, null, () -> Game.number(me, Game.life), v -> Game.number(me, Game.life, v));
        flag(PLAYER, "full_oxygen", true, null, on -> Hooks.air = on, () -> Game.number(bag, "oxygen", ((Number) Game.call(bag, "getMaxOxygen")).doubleValue()), "air");
        number(PLAYER, "oxygen", Host.Kind.FLOAT, true, null, () -> Game.number(bag, "oxygen"), v -> Game.number(bag, "oxygen", v));
        flag(PLAYER, "full_energy", true, null, on -> Hooks.suitPower = on, () -> Game.number(bag, "energy", ((Number) Game.call(bag, "getMaxEnergy")).doubleValue()), "power");
        number(PLAYER, "energy", Host.Kind.FLOAT, true, null, () -> Game.number(bag, "energy"), v -> Game.number(bag, "energy", v));
        flag(PLAYER, "no_heat_cold", true, null, on -> Hooks.noHeat = on, null, "heat");
        flag(PLAYER, "no_radiation", true, null, on -> Hooks.noRadiation = on, null, "radiation");
        times(PLAYER, "run_speed", Game.walk != null, null, v -> {
            run = v;
            walked = Float.NaN;
        }, "moving");
        times(PLAYER, "jump_height", Game.jump != null, null, v -> {
            // How high a jump goes grows with the square of its speed.
            leap = Math.sqrt(Math.max(0, v));
            jumped = Float.NaN;
        }, "moving");
        flag(PLAYER, "fly", Game.flying != null, null, null, null, "moving");
        double[] normal = {Double.NaN};
        times(PLAYER, "fly_speed", Game.flySpeed != null, null, v -> {
            if (Double.isNaN(normal[0])) normal[0] = Game.number(null, Game.flySpeed);
            Game.number(null, Game.flySpeed, normal[0] * v);
        });

        button(PLAYER, "to_look", jump && Game.lookedAt != null, null, () -> {
            float[] p = Game.xyz(Game.get(null, Game.lookedAt));
            go(p[0], p[1] + 2, p[2]);
        });
        button(PLAYER, "to_spawn", jump, null, () -> {
            double x = ((Number) Game.call(events, "getSpawnX")).doubleValue(), y = ((Number) Game.call(events, "getSpawnY")).doubleValue(), z = ((Number) Game.call(events, "getSpawnZ")).doubleValue();
            goToGround(x, y, z);
        });
        button(PLAYER, "to_home", jump, null, () -> {
            double x = Game.number(info, "homeX"), y = Game.number(info, "homeY"), z = Game.number(info, "homeZ");
            if (x == 0 && z == 0) tell("You do not have a home yet. Build a living compartment and step inside.");
            else go(x, y + 0.5, z);
        });
        button(PLAYER, "to_vehicle", jump && all(Game.each, Game.gone, Hooks.vehicle), null, () -> {
            Object v = nearestVehicle();
            if (v == null) {
                tell("There is no vehicle to go to.");
                return;
            }
            float[] p = Game.xyz(Game.get(v, Game.place));
            go(p[0] + 4, Math.max(p[1], ground(p[0] + 4, p[2])) + 2, p[2]);
        });
        button(PLAYER, "to_waypoint", jump, null, () -> {
            // Your own ones first, then those everyone in the game sees.
            List<Object> all = new ArrayList<>();
            for (Object of : new Object[] {progress, info}) {
                Object some = Game.get(of, "waypoints");
                if (some != null) all.addAll((Collection<?>) some);
            }
            if (all.isEmpty()) {
                tell("Set a waypoint on the map first.");
                return;
            }
            Object p = all.get(all.size() - 1);
            goToGround(Game.number(p, "portalsX"), -1000, Game.number(p, "portalsZ"));
        });
        button(PLAYER, "to_friend", jump, null, () -> {
            Object mine = Game.get(me, Game.id);
            float[] best = null;
            for (Map.Entry<?, ?> e : new HashMap<>((Map<?, ?>) Game.get(Game.get(world, "entityManager"), "otherPlayersPos")).entrySet()) {
                if (e.getKey().equals(mine) || e.getValue() == null) continue;
                float[] p = Game.xyz(e.getValue());
                if (best == null || far(at(), p) < far(at(), best)) best = p;
            }
            if (best == null) tell("Nobody else is in this game.");
            else go(best[0] + 1, best[1] + 1, best[2]);
        });
        button(PLAYER, "save_spot", jump, null, () -> {
            spot = at();
            tell("This spot is remembered.");
        });
        button(PLAYER, "to_spot", jump, null, () -> {
            if (spot == null) tell("Remember a spot first.");
            else go(spot[0], spot[1] + 0.5, spot[2]);
        });
        button(PLAYER, "to_before", jump, null, () -> {
            if (left == null) tell("You have not teleported yet.");
            else go(left[0], left[1] + 0.5, left[2]);
        });
        button(PLAYER, "up", jump, null, () -> {
            float[] p = at();
            go(p[0], p[1] + 50, p[2]);
        });
    }

    private static float[] spot;

    private static void money() {
        boolean give = all(Game.receive, Game.remove, Game.itemTable, Game.itemId, Game.itemName, Game.itemById);
        flag(MONEY, "free_building", true, null, on -> Hooks.freeBuilding = on, null, "canPay", "pay");
        flag(MONEY, "free_crafting", give, null, on -> Hooks.freeCrafting = on, null, "canCraft", "craft");
        for (String name : MATERIALS) {
            number(MONEY, "has_" + Game.plain(name), Host.Kind.INT, give, () -> Game.item(name) != 0, () -> count(Game.item(name)), v -> have(Game.item(name), (int) v));
        }
        Host.Entry each = setting(MONEY, "each_amount", Host.Kind.INT, 100, give, null, null);
        button(MONEY, "give_each", give, null, () -> {
            for (String name : MATERIALS) give(Game.item(name), (int) Math.max(1, each.value));
        });
    }

    private static void items() {
        boolean give = all(Game.receive, Game.itemTable, Game.itemId, Game.itemName);
        setting(ITEMS, "give_amount", Host.Kind.INT, 10, give, null, null);
        for (String[] k : new String[][] {{"material", "a material"}, {"part", "a part"}, {"advanced", "an advanced part"}, {"gear", "a piece of gear"}}) {
            choice(ITEMS, k[0] + "_choice", give, null);
            button(ITEMS, "give_" + k[0], give, null, () -> giveChosen(k[0] + "_choice", k[1]));
        }
        button(ITEMS, "fill_stacks", give && all(Game.itemById, Game.stackable), null, Cheats::fillStacks);
        setting(ITEMS, "stack_size", Host.Kind.INT, 0, true, null, v -> {
            if (v > 0) Hooks.stack = (int) v;
            Hooks.bigStacks = v > 0;
        }, "stacks");
        times(ITEMS, "craft_speed", true, null, v -> Hooks.crafting = (float) v, "craftTime");
        flag(ITEMS, "keep_consumables", true, null, on -> Hooks.keepConsumables = on, null, "consume");
    }

    private static void units() {
        flag(UNITS, "vehicle_energy", Hooks.vehicle != null, HOST, on -> Hooks.vehiclePower = on, null, "power");
        times(UNITS, "vehicle_speed", Game.vehicle != null && !Game.topSpeeds.isEmpty(), null, v -> vehicleTimes = v);
        button(UNITS, "bring_vehicle", all(Game.each, Game.gone, Hooks.vehicle, Game.moveTo), HOST, () -> {
            Object v = nearestVehicle();
            if (v == null) {
                tell("There is no vehicle to bring.");
                return;
            }
            float[] p = at();
            Game.set(v, Game.moveTo, Game.vector(p[0] + 8, Math.max(p[1], ground(p[0] + 8, p[2])) + 3, p[2]));
        });
        times(UNITS, "conveyor_speed", true, HOST, v -> {
            Hooks.conveyorsChanged = true;
            Hooks.conveyors = (float) v;
        }, "road");
    }

    private static void planet() {
        boolean machines = all(Game.itemTable, Game.itemMade, Game.itemId, Game.itemName);
        flag(WORLD, "free_power", machines, HOST, on -> powerFree = on, null);
        flag(WORLD, "free_water", machines, HOST, on -> waterFree = on, null);
        times(WORLD, "power_output", machines, HOST, v -> powerTimes = v);
        times(WORLD, "water_output", machines, HOST, v -> waterTimes = v);
        times(WORLD, "machine_speed", true, HOST, v -> Hooks.machines = (float) v, "craftTime", "produceTime");
        times(WORLD, "miner_speed", true, HOST, v -> Hooks.miners = (float) v, "mineTime");
        flag(WORLD, "keep_materials", true, HOST, on -> {
            Hooks.forgetMaterials();
            Hooks.keepMaterials = on;
        }, null, "payMachine", "keep");

        number(WORLD, "hour", Host.Kind.FLOAT, true, HOST, () -> world("idTIME") % 24, Cheats::hour);
        flag(WORLD, "stop_time", true, HOST, on -> clockStopped = on, null);
        times(WORLD, "time_speed", true, HOST, v -> clockTimes = v);
        double[] hours = {7, 12, 19, 0};
        String[] named = {"dawn", "noon", "dusk", "midnight"};
        for (int i = 0; i < 4; i++) {
            double h = hours[i];
            button(WORLD, named[i], true, HOST, () -> hour(h));
        }
        boolean weather = Game.setWeather != null && Game.weather.size() >= 6;
        choice(WORLD, "weather_choice", weather, HOST);
        button(WORLD, "change_weather", weather, HOST, () -> {
            int key = Host.find("weather_choice").picked();
            boolean day = Math.abs(world("idTIME") % 24 - 13) < 6;
            int which = key == Host.key32("clear") ? 0 : key == Host.key32("fog") ? 1 : key == Host.key32("clouds") ? 3 : key == Host.key32("storm") ? day ? 4 : 5 : -1;
            if (which < 0) tell("Pick the weather in Paradox first.");
            else Game.invoke(Game.setWeather, Game.get(world, "weatherManager"), Game.get(null, Game.weather.get(which)));
        });

        times(WORLD, "terraforming", all(Game.improveClimate, Game.cleanWater), HOST, v -> Hooks.greening = (float) v, "green", "climate", "water");
        button(WORLD, "green_here", Game.irrigate != null, HOST, () -> {
            around(32, (x, z) -> Game.invoke(Game.irrigate, world, x, z, 0.999f, 255));
            tell("The land around you turns green.");
        });
        button(WORLD, "clean_here", Game.cleanWater != null, HOST, () -> {
            around(64, (x, z) -> {
                for (int i = 0; i < 255; i++) Game.invoke(Game.cleanWater, world, x, z, 1f);
            });
            tell("The water around you is clean.");
        });
        button(WORLD, "climate_here", all(Game.improveClimate, Game.climateAt), HOST, () -> {
            around(64, (x, z) -> {
                Object biome = Game.invoke(Game.climateAt, null, x, z, 6);
                for (int i = 0; i < 255; i++) Game.invoke(Game.improveClimate, world, x, z, 1f, biome);
            });
            tell("The climate around you is mild.");
        });
        progress("atmosphere", "bluesky", Host.Kind.FLOAT, 100);
        progress("oxygen_made", "oxygen", Host.Kind.FLOAT, 1);
        progress("water_cleaned", "water", Host.Kind.FLOAT, 1);
        progress("radiation_cleaned", "radiation", Host.Kind.FLOAT, 1);
        statistic("cold_fixed", 23);
        statistic("heat_fixed", 24);
        progress("birds", "birds", Host.Kind.INT, 1);
        progress("population", "population", Host.Kind.INT, 1);
        flag(WORLD, "no_disasters", true, HOST, null, null);
        number(WORLD, "disaster_in", Host.Kind.INT, true, HOST, () -> Game.number(progress, "vagueDist") / DISASTER_PACE, v -> Game.number(progress, "vagueDist", v * DISASTER_PACE));
    }

    private static void game() {
        boolean forGood = all(Game.itemTable, Game.itemId, Game.itemName, Game.neededBy, Game.milestoneOf, Game.milestoneSize, Game.milestoneSet);
        flag(GAME, "all_unlocked", true, null, on -> Hooks.allUnlocked = on, null, "unlocked");
        button(GAME, "unlock_for_good", forGood, HOST, Cheats::unlockForGood);
        flag(GAME, "all_planets", true, null, on -> Hooks.allPlanets = on, null, "planet");
        choice(GAME, "planet_choice", true, HOST);
        button(GAME, "travel", true, HOST, () -> {
            int key = Host.find("planet_choice").picked();
            String[] names = {"Echo Prime", "Ocean World", "Aetheria", "Nova Terra", "Pyraxis"};
            for (int i = 0; i < names.length; i++)
                if (Host.key32(Game.plain(names[i])) == key) {
                    Game.call(Game.get(null, Game.named(Game.planets, "instance")), "changePlanet", i);
                    return;
                }
            tell("Pick a planet in Paradox first.");
        });
        button(GAME, "reveal_ores", true, HOST, Cheats::revealOres);
        choice(GAME, "mode_choice", Game.mode != null, HOST);
        button(GAME, "change_mode", Game.mode != null, HOST, () -> {
            int key = Host.find("mode_choice").picked();
            String[] names = {"normal", "hardcore", "creative", "relaxed"};
            for (int i = 0; i < names.length; i++)
                if (Host.key32(names[i]) == key) {
                    world("&gamemode", i);
                    Game.number(me, Game.mode, i);
                    Game.number(info, "gamemode", i);
                    return;
                }
            tell("Pick a game mode in Paradox first.");
        });
        button(GAME, "save_game", true, HOST, () -> {
            Game.call(world, "save");
            tell("The game is saved.");
        });
    }

    private static Object lastWorld;
    private static long worldSince;
    private static int looked;
    private static final int[] LOOK_AGAIN = {1000, 5000, 20000};

    static void everyFrame() {
        long now = System.nanoTime() / 1000000;
        if (looked < LOOK_AGAIN.length && now - worldSince > LOOK_AGAIN[looked]) {
            looked++;
            Game.lookAgain();
        }
        if (world != lastWorld) {
            // Another save or planet: its clock, its vehicles and the names of its items are new.
            lastWorld = world;
            worldSince = now;
            looked = 0;
            Game.lookAgain();
            clockNormal = Double.NaN;
            tuned = null;
            tunedFrom.clear();
            Hooks.forgetMaterials();
        }
        part("full_health", () -> {
            if (Host.on("full_health") && Game.number(me, Game.life) < 100) Game.number(me, Game.life, 100);
        });
        part("vehicle_speed", Cheats::tune);
        if (!host) return;
        part("free_power", Cheats::machines);
        part("stop_time", Cheats::clock);
        part("no_disasters", () -> {
            if (Host.on("no_disasters") && Game.number(progress, "vagueDist") < NO_DISASTER - 1000) Game.number(progress, "vagueDist", NO_DISASTER);
        });
    }

    private static final Map<String, Boolean> failed = new HashMap<>();

    // One part that fails must not take the rest with it.
    private static void part(String name, Runnable r) {
        try {
            r.run();
        } catch (RuntimeException e) {
            if (failed.put(name, true) == null) Host.report(e);
        }
    }
}
