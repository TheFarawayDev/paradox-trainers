package paradox.eden;

import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.net.JarURLConnection;
import java.net.URL;
import java.net.URLConnection;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;

// The game's own classes, by the names Names found. A member that is gone stays null here.
final class Game {
    private Game() {
    }

    static ClassLoader loader;
    static Names names;
    static Field me, here, hosting, id, bag, info, life, mode, creative, place, moveTo, gone, walk, jump, flying, flySpeed, lookedAt;
    static Field itemName, itemMade, milestoneOf, neededBy, milestoneSize, stackable, itemTable;
    static Method vehicle, each, itemId, itemById, milestoneSet, climateAt, setWeather;
    static Method improveClimate, cleanWater, irrigate, receive, remove;
    static Class<?> vector, container, transaction, infoClass, world, planets, descriptor, item, cost;
    static final List<Field> topSpeeds = new ArrayList<>(), costs = new ArrayList<>(), itemStores = new ArrayList<>(), weather = new ArrayList<>();

    static Class<?> type(String name) throws ClassNotFoundException {
        return Class.forName(name.replace('/', '.'), false, loader);
    }

    private static Field field(Names.Ref r) {
        if (r == null) return null;
        try {
            for (Class<?> c = type(r.owner); c != null; c = c.getSuperclass())
                for (Field f : c.getDeclaredFields())
                    if (f.getName().equals(r.name) && f.getType().descriptorString().equals(r.desc)) {
                        f.setAccessible(true);
                        return f;
                    }
        } catch (ClassNotFoundException | RuntimeException | LinkageError e) {
            return null;
        }
        return null;
    }

    private static String shape(Method m) {
        StringBuilder d = new StringBuilder("(");
        for (Class<?> p : m.getParameterTypes()) d.append(p.descriptorString());
        return d.append(')').append(m.getReturnType().descriptorString()).toString();
    }

    private static Method method(Names.Ref r) {
        if (r == null) return null;
        try {
            for (Class<?> c = type(r.owner); c != null; c = c.getSuperclass())
                for (Method m : c.getDeclaredMethods())
                    if (m.getName().equals(r.name) && shape(m).equals(r.desc)) {
                        m.setAccessible(true);
                        return m;
                    }
        } catch (ClassNotFoundException | RuntimeException | LinkageError e) {
            return null;
        }
        return null;
    }

    // A member that kept its name, in the class or above it.
    private static final Map<String, Field> found = new HashMap<>();

    static Field named(Class<?> in, String name) {
        return found.computeIfAbsent(in.getName() + " " + name, k -> {
            for (Class<?> c = in; c != null; c = c.getSuperclass())
                for (Field f : c.getDeclaredFields())
                    if (f.getName().equals(name)) {
                        f.setAccessible(true);
                        return f;
                    }
            return null;
        });
    }

    static Method namedMethod(Class<?> in, String name, int arguments) {
        for (Class<?> c = in; c != null; c = c.getSuperclass())
            for (Method m : c.getDeclaredMethods())
                if (m.getName().equals(name) && m.getParameterCount() == arguments && !m.isBridge()) {
                    m.setAccessible(true);
                    return m;
                }
        return null;
    }

    static Object get(Object o, String name) {
        Field f = named(o.getClass(), name);
        if (f == null) throw new IllegalStateException("no " + name);
        return get(o, f);
    }

    static Object get(Object o, Field f) {
        try {
            return f.get(o);
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }

    static void set(Object o, Field f, Object v) {
        try {
            f.set(o, v);
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }

    static double number(Object o, Field f) {
        Object v = get(o, f);
        return v instanceof Boolean ? (Boolean) v ? 1 : 0 : ((Number) v).doubleValue();
    }

    static double number(Object o, String name) {
        return number(o, named(o.getClass(), name));
    }

    static void number(Object o, String name, double v) {
        number(o, named(o.getClass(), name), v);
    }

    static void number(Object o, Field f, double v) {
        Class<?> t = f.getType();
        Object boxed;
        if (t == float.class) boxed = (float) v;
        else if (t == int.class) boxed = (int) Math.round(v);
        else if (t == long.class) boxed = Math.round(v);
        else if (t == boolean.class) boxed = v != 0;
        else boxed = v;
        set(o, f, boxed);
    }

    static Object call(Object o, String name, Object... a) {
        Method m = namedMethod(o.getClass(), name, a.length);
        if (m == null) throw new IllegalStateException("no " + name);
        return invoke(m, o, a);
    }

    static Object invoke(Method m, Object o, Object... a) {
        try {
            return m.invoke(o, a);
        } catch (Exception e) {
            throw new IllegalStateException(String.valueOf(m), e);
        }
    }

    static byte[] bytes(String name) {
        try (InputStream in = loader.getResourceAsStream(name + ".class")) {
            return in == null ? null : in.readAllBytes();
        } catch (IOException e) {
            return null;
        }
    }

    private static List<String> allClasses() {
        List<String> out = new ArrayList<>();
        try {
            URL u = loader.getResource(Names.CONTAINER + ".class");
            URLConnection c = u == null ? null : u.openConnection();
            if (c instanceof JarURLConnection) {
                c.setUseCaches(false);
                try (JarFile jar = ((JarURLConnection) c).getJarFile()) {
                    for (Enumeration<JarEntry> e = jar.entries(); e.hasMoreElements(); ) {
                        String n = e.nextElement().getName();
                        if (n.startsWith(Names.G) && n.endsWith(".class")) out.add(n.substring(0, n.length() - 6));
                    }
                }
            }
        } catch (IOException | RuntimeException e) {
            // Only the speed of vehicles needs the whole list.
        }
        return out;
    }

    private static boolean shared(Field f) {
        return Modifier.isStatic(f.getModifiers());
    }

    // Reads the game's classes; false when they are not the ones this helper knows its way around in.
    static boolean find(ClassLoader from) throws ClassNotFoundException {
        loader = from;
        names = new Names(Game::bytes);
        names.resolve(allClasses());
        Map<String, Names.Ref> r = names.refs;
        me = field(r.get("me"));
        here = field(r.get("here"));
        bag = field(r.get("bag"));
        info = field(r.get("info"));
        id = field(r.get("id"));
        place = field(r.get("place"));
        moveTo = field(r.get("moveTo"));
        hosting = field(r.get("hosting"));
        if (me == null || here == null || bag == null || info == null || id == null || place == null || hosting == null) return false;
        vector = type(Names.VECTOR);
        container = type(Names.CONTAINER);
        transaction = type(Names.TRANSACTION);
        infoClass = type(Names.INFO);
        planets = type(Names.PLANETS);
        descriptor = type(Names.DESCRIPTOR);
        cost = type(Names.COST);
        world = type(names.types.get("world"));
        item = type(names.types.get("item"));
        life = field(r.get("life"));
        mode = field(r.get("mode"));
        creative = field(r.get("creative"));
        gone = field(r.get("gone"));
        walk = field(r.get("walk"));
        jump = field(r.get("jump"));
        flying = field(r.get("flying"));
        flySpeed = field(r.get("flySpeed"));
        lookedAt = field(r.get("lookedAt"));
        itemName = field(r.get("itemName"));
        itemMade = field(r.get("itemMade"));
        itemTable = field(r.get("itemTable"));
        stackable = field(r.get("stackable"));
        milestoneOf = field(r.get("milestoneOf"));
        neededBy = field(r.get("neededBy"));
        milestoneSize = field(r.get("milestoneSize"));
        vehicle = method(r.get("vehicle"));
        each = method(r.get("each"));
        itemId = method(r.get("itemId"));
        itemById = method(r.get("itemById"));
        milestoneSet = method(r.get("milestoneSet"));
        climateAt = method(r.get("climate"));
        setWeather = method(r.get("setWeather"));
        improveClimate = namedMethod(world, "improveConditionsAt", 4);
        cleanWater = namedMethod(world, "filterWaterAt", 3);
        irrigate = namedMethod(world, "irrigateAt", 4);
        receive = namedMethod(transaction, "requestReceiveElement", 4);
        remove = namedMethod(transaction, "requestRemoveElement", 3);
        for (Names.Ref t : names.topSpeeds) {
            Field f = field(t);
            if (f != null) topSpeeds.add(f);
        }
        for (Field f : item.getDeclaredFields()) {
            if (!shared(f) && f.getType() == cost) costs.add(f);
            // The other place items are kept in: a static map of them.
            else if (shared(f) && each != null && f.getType() == each.getDeclaringClass()) itemStores.add(f);
            else continue;
            f.setAccessible(true);
        }
        if (setWeather != null)
            for (String n : names.weather) {
                Field f = field(new Names.Ref(names.types.get("weather"), n, setWeather.getParameterTypes()[0].descriptorString()));
                if (f != null) weather.add(f);
            }
        Hooks.player = type(names.types.get("crafter"));
        if (names.types.get("powered") != null) Hooks.vehicle = type(names.types.get("powered"));
        Hooks.owner = named(container, "entity");
        Hooks.producing = named(container, "producing");
        Hooks.amount = named(container, "amount");
        Hooks.typeId = named(container, "typeId");
        Hooks.slots = named(container, "nbSlots");
        Hooks.slotsIn = named(container, "nbSlotsIn");
        Class<?> road = type(Names.ROAD);
        Hooks.conveyor = named(road, "conveyorSpeed");
        Hooks.roadType = named(road, "roadType");
        if (Hooks.roadType != null) Hooks.conveyorNormal = named(Hooks.roadType.getType(), "conveySpeed");
        return true;
    }

    // ---------------------------------------------------------------------- changes to the game's code

    private static final class Place {
        final String type;
        final List<ClassFile.Patch> patches = new ArrayList<>();

        Place(String type) {
            this.type = type;
        }
    }

    private static final Map<String, Place> places = new LinkedHashMap<>();

    private static void hook(String type, String method, String desc, String hook, char then, String value) {
        ClassFile f = type == null ? null : names.file(type);
        ClassFile.Member m = f == null ? null : f.method(method, desc);
        if (m == null || m.code < 0) {
            missing.add(hook);
            return;
        }
        ClassFile.Patch p = new ClassFile.Patch(m, hook, then, value);
        if (fits(p)) places.computeIfAbsent(type, Place::new).patches.add(p);
        else missing.add(hook);
    }

    private static void hook(String type, String method, String desc, String hook, char then) {
        hook(type, method, desc, hook, then, null);
    }

    private static void hook(Names.Ref r, String hook, char then) {
        hook(r == null ? null : r.owner, r == null ? "" : r.name, r == null ? "" : r.desc, hook, then, null);
    }

    // Hooks that are not in place; the cheats that need one are left out.
    static final Set<String> missing = new java.util.HashSet<>();

    private static boolean fits(ClassFile.Patch p) {
        String want = ClassFile.hookDesc(p);
        for (Method m : Hooks.class.getDeclaredMethods())
            if (m.getName().equals(p.hook) && shape(m).equals(want)) return true;
        return false;
    }

    static void hooksLost(String type) {
        for (ClassFile.Patch p : places.get(type).patches) missing.add(p.hook);
    }

    // The game's classes with the hooks in them, by name.
    static Map<String, byte[]> changed() {
        places.clear();
        missing.clear();
        String living = "L" + names.types.get("living") + ";", items = "L" + names.types.get("item") + ";", cost = "L" + Names.COST + ";";
        String world = names.types.get("world"), milestones = "L" + names.types.get("milestone") + ";";
        hook(names.refs.get("damage"), "damage", 'V');
        hook(names.refs.get("moving"), "moving", 'S');
        hook(world, "temperatureAt", "(FFF" + living + ")F", "heat", 'F', "comfortable");
        hook(world, "getRadiationsAt", "(FF" + living + ")F", "radiation", '0');
        hook(Names.CONTAINER, "useOxygen", "(F)Z", "air", 'T');
        hook(Names.CONTAINER, "useEnergy", "(F)Z", "power", 'T');
        hook(Names.CONTAINER, "canuseEnergy", "(F)Z", "power", 'T');
        hook(Names.CONTAINER, "canpay", "(I" + cost + "Z)Z", "canPay", 'T');
        hook(Names.CONTAINER, "pay", "(" + cost + "IZ)Z", "payMachine", 'T');
        hook(Names.CONTAINER, "canCraft", "(" + items + ")Z", "canCraft", 'T');
        hook(Names.CONTAINER, "getMaxPerSlot", "()I", "stacks", 'I', "stackSize");
        hook(Names.CONTAINER, "askCraft", "(F" + items + ")Z", "craftTime", '1');
        hook(Names.CONTAINER, "tryToProduce", "(F" + items + items + "Z)Z", "keep", 'C');
        hook(Names.CONTAINER, "tryToProduce", "(F" + items + items + "Z)Z", "produceTime", '1');
        hook(Names.CONTAINER, "tryToMine", "(F" + items + ")Z", "mineTime", '1');
        hook(Names.TRANSACTION, "requestPay", "(" + living + "I" + cost + ")V", "pay", 'V');
        hook(Names.TRANSACTION, "requestCraftElement", "(" + living + "I)V", "craft", 'V');
        hook(Names.TRANSACTION, "requestConsumeElement", "(" + living + "I)V", "consume", 'V');
        hook(world, "isElementUnlocked", "(" + items + ")Z", "unlocked", 'T');
        hook(world, "isUnlockedMilestone", "(" + milestones + ")Z", "unlocked", 'T');
        hook(Names.INFO, "unlockedElement", "(" + items + ")Z", "unlocked", 'T');
        hook(Names.INFO, "unlockedMilestone", "(" + milestones + ")Z", "unlocked", 'T');
        // Or the game would hand out achievements for what only looks unlocked.
        hook(names.refs.get("milestoneAward"), "unlocked", 'V');
        hook(Names.PLANETS, "isUnlocked", "(I)Z", "planet", 'T');
        hook(world, "irrigateAt", "(FFFI)V", "green", '4');
        Names.Ref climate = names.refs.get("climate");
        hook(world, "improveConditionsAt", climate == null ? "" : "(FFF" + climate.desc.substring(5) + ")V", "climate", 'C');
        hook(world, "filterWaterAt", "(FFF)V", "water", 'C');
        boolean conveyor = false;
        ClassFile road = names.file(Names.ROAD);
        if (road != null && Hooks.conveyor != null && Hooks.conveyorNormal != null)
            for (ClassFile.Member m : road.methods) {
                boolean reads = false, writes = false;
                for (ClassFile.Insn i : m.insns()) {
                    reads |= i.op == 180 && i.name.equals("conveyorSpeed");
                    writes |= i.op == 181 && i.name.equals("canConvey");
                }
                if (!reads || !writes) continue;
                hook(Names.ROAD, m.name, m.desc, "road", 'S');
                conveyor = true;
            }
        if (!conveyor) missing.add("road");
        Map<String, byte[]> out = new LinkedHashMap<>();
        for (Place p : places.values()) {
            try {
                out.put(p.type, names.file(p.type).patched(p.patches));
            } catch (RuntimeException e) {
                hooksLost(p.type);
            }
        }
        return out;
    }

    // ------------------------------------------------------------------------------------ the items

    private static final Map<String, Object> byName = new HashMap<>();
    private static final List<Object> allMade = new ArrayList<>(), allItems = new ArrayList<>();
    private static Object indexed;

    // Letters and digits only: the game writes the small 2 in "O2" in its own way.
    static String plain(String s) {
        StringBuilder o = new StringBuilder();
        for (char c : s.toLowerCase(Locale.ROOT).toCharArray())
            if (c >= 'a' && c <= 'z' || c >= '0' && c <= '9') o.append(c);
        return o.toString();
    }

    private static void put(Object i) {
        if (i == null) return;
        String n = (String) get(i, itemName);
        if (n == null || n.isEmpty() || n.startsWith("<") || (Integer) invoke(itemId, i) == 0) return;
        byName.putIfAbsent(plain(n), i);
    }

    private static void index() {
        Object[] table = (Object[]) get(null, itemTable);
        if (indexed == table && !allItems.isEmpty()) return;
        byName.clear();
        allMade.clear();
        allItems.clear();
        List<Object> all = new ArrayList<>();
        for (Object o : table) if (o != null) all.add(o);
        for (Field f : itemStores) {
            Object store = get(null, f);
            if (store == null) continue;
            for (Object o : (Iterable<?>) invoke(each, store)) if (item.isInstance(o)) all.add(o);
        }
        // What recipes are made of comes first: many building blocks share the name of a material.
        Field parts = named(cost, "element");
        for (Object o : all)
            for (Field f : costs) {
                Object c = get(o, f);
                Object[] e = c == null ? null : (Object[]) get(c, parts);
                if (e != null) for (Object p : e) put(p);
            }
        for (Object o : all) put(o);
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        for (Object o : all) {
            if (!seen.add(o)) continue;
            allItems.add(o);
            Object d = itemMade == null ? null : get(o, itemMade);
            if (d != null && seen.add(d)) allMade.add(d);
        }
        indexed = table;
    }

    // The game gives items their names and recipes anew for every world and planet.
    static void lookAgain() {
        indexed = null;
    }

    static List<Object> items() {
        index();
        return allItems;
    }

    // Every machine, vehicle and tool, by its description.
    static List<Object> made() {
        index();
        return allMade;
    }

    // The number the game knows an item by; 0 when there is none of that name.
    static int item(String name) {
        index();
        Object i = byName.get(plain(name));
        return i == null ? 0 : (Integer) invoke(itemId, i);
    }

    // The name behind a choice in Paradox; null when the game has no such thing.
    static String chosen(int key) {
        index();
        for (Map.Entry<String, Object> e : byName.entrySet())
            if (Host.key32(e.getKey()) == key) return (String) get(e.getValue(), itemName);
        return null;
    }

    // ------------------------------------------------------------------------------------- vectors

    static float[] xyz(Object v) {
        return new float[] {(float) number(v, "x"), (float) number(v, "y"), (float) number(v, "z")};
    }

    static Object vector(double x, double y, double z) {
        try {
            return vector.getConstructor(float.class, float.class, float.class).newInstance((float) x, (float) y, (float) z);
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }
}
