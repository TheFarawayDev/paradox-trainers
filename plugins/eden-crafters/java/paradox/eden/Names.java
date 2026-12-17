package paradox.eden;

import java.util.ArrayList;
import java.util.Collection;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.function.Function;
import java.util.function.Predicate;

// Most of the game's classes and members are shipped under short made-up names that change from one
// version to the next. The ones that keep their names (Container, Transaction, PlayerInfo and others)
// use them, so each hidden name is read here from the code that uses it. What is not found stays null,
// and only the cheats that need it are left out.
final class Names {
    static final String G = "net/osaris/alchemist/";
    static final String CONTAINER = G + "descriptors/Container", COST = G + "descriptors/Cost", DESCRIPTOR = G + "descriptors/EventDescriptor",
        TRANSACTION = G + "multiplayer/Transaction", INFO = G + "multiplayer/PlayerInfo", PLANETS = G + "multiplayer/Interplanetary",
        PORTAL = G + "multiplayer/Portal", SERVER_WORLD = G + "server/world/ServerWorld", ROAD = G + "world/road/Road",
        ROAD_POSER = G + "world/road/RoadPoser", MOB = G + "descriptors/MobType", VECTOR = "com/badlogic/gdx/math/Vector3";
    static final String V3 = "L" + VECTOR + ";";

    // A field or method: class, name and descriptor, as the code names it.
    static final class Ref {
        final String owner, name, desc;

        Ref(String owner, String name, String desc) {
            this.owner = owner;
            this.name = name;
            this.desc = desc;
        }

        Ref(ClassFile.Insn i) {
            this(i.owner, i.name, i.desc);
        }

        Ref(ClassFile.Member m) {
            this(m.in.name, m.name, m.desc);
        }

        public String toString() {
            return owner.replace(G, "") + "." + name + " " + desc.replace(G, "");
        }
    }

    private final Function<String, byte[]> bytes;
    private final Map<String, ClassFile> read = new HashMap<>();
    final Map<String, String> types = new TreeMap<>();
    final Map<String, Ref> refs = new TreeMap<>();
    final List<Ref> topSpeeds = new ArrayList<>();
    final List<String> weather = new ArrayList<>();

    Names(Function<String, byte[]> bytes) {
        this.bytes = bytes;
    }

    ClassFile file(String name) {
        return read.computeIfAbsent(name, n -> {
            byte[] b = bytes.apply(n);
            return b == null ? null : new ClassFile(b);
        });
    }

    boolean extended(String type, String base) {
        while (type != null && type.startsWith(G)) {
            if (type.equals(base)) return true;
            ClassFile c = file(type);
            type = c == null ? null : c.superName;
        }
        return false;
    }

    // ------------------------------------------------------------------------- looking through code

    private interface Found<T> {
        T get();
    }

    private static <T> T orNull(Found<T> f) {
        try {
            return f.get();
        } catch (RuntimeException e) {
            return null;
        }
    }

    private List<ClassFile.Insn> code(String type, String name, String desc) {
        return file(type).method(name, desc).insns();
    }

    private static ClassFile.Insn first(List<ClassFile.Insn> code, Predicate<ClassFile.Insn> p) {
        for (ClassFile.Insn i : code) if (p.test(i)) return i;
        return null;
    }

    private static boolean getsStatic(ClassFile.Insn i) { return i.op == 178; }
    private static boolean gets(ClassFile.Insn i) { return i.op == 180; }
    private static boolean puts(ClassFile.Insn i) { return i.op == 181; }
    private static boolean calls(ClassFile.Insn i) { return i.op >= 182 && i.op <= 185; }
    private static boolean loads(ClassFile.Insn i) { return i.op >= 21 && i.op <= 45; }

    private static String inner(String desc) {
        desc = desc.substring(desc.indexOf(')') + 1);
        while (desc.startsWith("[")) desc = desc.substring(1);
        return desc.startsWith("L") ? desc.substring(1, desc.length() - 1) : null;
    }

    private static String fieldType(ClassFile c, String name) {
        for (ClassFile.Member m : c.fields) if (m.name.equals(name)) return inner(m.desc);
        return null;
    }

    private void type(String key, Found<String> f) {
        String v = orNull(f);
        if (v != null) types.put(key, v);
    }

    private void ref(String key, Found<Ref> f) {
        Ref v = orNull(f);
        if (v != null) refs.put(key, v);
    }

    private Ref find(String type, String name, String desc, Predicate<ClassFile.Insn> p) {
        return new Ref(first(code(type, name, desc), p));
    }

    // The field read just before a named one is written: "info.life = player.<hidden>".
    private Ref sourceOf(String type, String method, String desc, String written) {
        List<ClassFile.Insn> c = code(type, method, desc);
        for (int i = 1; i < c.size(); i++)
            if (puts(c.get(i)) && c.get(i).name.equals(written)) {
                for (int k = i - 1; k >= 0 && k > i - 4; k--)
                    if (gets(c.get(k)) && !c.get(k).owner.equals(VECTOR)) return new Ref(c.get(k));
            }
        return null;
    }

    private static boolean isFloat(ClassFile.Insn i, float v) {
        return i.value instanceof Float && (Float) i.value == v;
    }

    // ------------------------------------------------------------------------------------ the search

    void resolve(Collection<String> allClasses) {
        type("living", () -> fieldType(file(CONTAINER), "entity"));
        type("item", () -> fieldType(file(COST), "element"));
        type("world", () -> file(SERVER_WORLD).superName);
        String living = types.get("living"), item = types.get("item"), world = types.get("world");
        String one = "(L" + living + ";)", items = "L" + item + ";";
        type("milestone", () -> inner(ClassFile.arguments(file(INFO).method("unlockedMilestone", null).desc).get(0)));
        type("entities", () -> fieldType(file(world), "entityManager"));
        type("crafter", () -> first(code(CONTAINER, "askCraft", "(F" + items + ")Z"), i -> i.op == 193).name);
        type("powered", () -> first(code(CONTAINER, "canuseEnergy", "(F)Z"), i -> i.op == 193).name);
        String entities = types.get("entities"), crafter = types.get("crafter"), powered = types.get("powered"), milestone = types.get("milestone");

        ref("me", () -> find(CONTAINER, "askCraft", "(F" + items + ")Z", i -> getsStatic(i) && !i.desc.equals(items) && extended(inner(i.desc), living)));
        type("player", () -> inner(refs.get("me").desc));
        String player = types.get("player");
        ref("here", () -> find(PORTAL, "discovered", "()Z", i -> getsStatic(i) && i.desc.equals("L" + world + ";")));
        ref("hosting", () -> find(TRANSACTION, "handle", null, i -> getsStatic(i) && i.desc.equals("Z")));

        ref("id", () -> find(TRANSACTION, "requestCraftElement", null, i -> gets(i) && i.desc.equals("J")));
        ref("bag", () -> find(TRANSACTION, "requestConsumeElement", null, i -> gets(i) && i.desc.equals("L" + CONTAINER + ";")));
        ref("info", () -> find(INFO, "load", null, i -> puts(i) && i.desc.equals("L" + INFO + ";")));
        ref("life", () -> sourceOf(INFO, "save", one + "V", "life"));
        ref("mode", () -> sourceOf(INFO, "save", one + "V", "gamemode"));
        ref("creative", () -> sourceOf(INFO, "save", one + "V", "isCreative"));
        ref("place", () -> sourceOf(INFO, "save", one + "V", "posX"));
        ref("moveTo", () -> find(INFO, "load", null, i -> puts(i) && i.desc.equals(V3)));
        ref("damage", () -> {
            for (ClassFile.Member m : file(player).methods)
                if (m.desc.endsWith(";L" + living + ";F" + V3 + "F)V")) return new Ref(m);
            return null;
        });
        ref("vehicle", () -> find(entities, "update", "(F)V", i -> i.op == 182 && i.desc.equals("()L" + living + ";")));
        ref("gone", () -> find(entities, "update", "(F)V", i -> puts(i) && i.desc.equals("Z") && i.owner.equals(player)));
        ref("each", () -> find(entities, "update", "(F)V", i -> calls(i) && i.desc.equals("()Ljava/lang/Iterable;")));

        ref("walk", () -> {
            for (ClassFile.Member m : file(crafter).methods) {
                List<ClassFile.Insn> c = m.insns();
                for (int i = 1; i + 2 < c.size(); i++)
                    if (isFloat(c.get(i), 0.6f) && gets(c.get(i - 1)) && c.get(i + 1).op == 98 && puts(c.get(i + 2)) && c.get(i + 2).name.equals(c.get(i - 1).name))
                        return new Ref(c.get(i + 2));
            }
            return null;
        });
        ref("jump", () -> {
            for (ClassFile.Member m : file(player).methods) {
                List<ClassFile.Insn> c = m.insns();
                for (int i = 0; i + 4 < c.size(); i++)
                    if (isFloat(c.get(i), 12.5f) && gets(c.get(i + 2)) && c.get(i + 3).op == 106 && puts(c.get(i + 4)) && c.get(i + 4).name.equals("y"))
                        return new Ref(c.get(i + 2));
            }
            return null;
        });
        // Falling is skipped for the player while flying: "!(this instanceof player) || !<flying> ...".
        ref("flying", () -> {
            for (ClassFile.Member m : file(living).methods) {
                if (!m.desc.equals("(F)V")) continue;
                List<ClassFile.Insn> c = m.insns();
                for (int i = 0; i + 2 < c.size() && i < 4; i++)
                    if (c.get(i).op == 193 && c.get(i).name.equals(player) && getsStatic(c.get(i + 2)) && c.get(i + 2).desc.equals("Z")) return new Ref(c.get(i + 2));
            }
            return null;
        });
        type("input", () -> refs.get("flying").owner);
        ref("moving", () -> {
            for (ClassFile.Member m : file(types.get("input")).methods)
                if (m.desc.equals("(F)V") && first(m.insns(), i -> puts(i) && i.owner.equals(MOB) && i.name.equals("vitesseRun")) != null) return new Ref(m);
            return null;
        });
        ref("flySpeed", () -> {
            List<ClassFile.Insn> c = code(types.get("input"), refs.get("moving").name, "(F)V");
            for (int i = 0; i + 3 < c.size(); i++)
                if (getsStatic(c.get(i)) && c.get(i).desc.equals("F") && c.get(i + 1).op == 118 && isFloat(c.get(i + 2), 2f) && c.get(i + 3).op == 106) return new Ref(c.get(i));
            return null;
        });
        ref("lookedAt", () -> {
            for (ClassFile.Member m : file(ROAD_POSER).methods) {
                List<ClassFile.Insn> c = m.insns();
                for (int i = 0; i + 1 < c.size(); i++)
                    if (getsStatic(c.get(i)) && c.get(i).owner.equals(types.get("input")) && c.get(i).desc.equals(V3) && calls(c.get(i + 1)) && c.get(i + 1).name.equals("sub"))
                        return new Ref(c.get(i));
            }
            return null;
        });

        ref("itemId", () -> find(CONTAINER, "askCraft", "(F" + items + ")Z", i -> calls(i) && i.owner.equals(item) && i.desc.equals("()I")));
        ref("itemById", () -> find(TRANSACTION, "handle", null, i -> i.op == 184 && i.desc.equals("(I)" + items)));
        ref("itemTable", () -> find(item, refs.get("itemById").name, "(I)" + items, i -> getsStatic(i) && i.desc.equals("[" + items)));
        ref("itemName", () -> find(CONTAINER, "canpay", "(IL" + COST + ";Z)Z", i -> gets(i) && i.owner.equals(item) && i.desc.equals("Ljava/lang/String;")));
        ref("stackable", () -> find(CONTAINER, "askCraft", "(F" + items + ")Z", i -> gets(i) && i.owner.equals(item) && i.desc.equals("Z")));
        ref("itemMade", () -> find(CONTAINER, "receiveElement", null, i -> gets(i) && i.owner.equals(item) && i.desc.equals("L" + DESCRIPTOR + ";")));

        ref("milestoneOf", () -> find(world, "unlockMilestone", "(" + items + ")Z", i -> gets(i) && i.owner.equals(item)));
        ref("neededBy", () -> find(INFO, "unlockedElement", null, i -> gets(i) && i.owner.equals(item)));
        ref("milestoneSize", () -> find(INFO, "unlockedMilestone", null, i -> gets(i) && i.owner.equals(milestone) && i.desc.equals("I")));
        ref("milestoneSet", () -> {
            for (ClassFile.Member m : file(milestone).methods) if (m.desc.equals("(IL" + INFO + ";)V")) return new Ref(m);
            return null;
        });
        ref("milestoneAward", () -> {
            for (ClassFile.Member m : file(milestone).methods) if (m.desc.equals("(L" + world + ";)V")) return new Ref(m);
            return null;
        });
        ref("climate", () -> find(world, "getRadiationsAt", null, i -> i.op == 184 && i.desc.startsWith("(FFI)L")));

        type("weather", () -> fieldType(file(world), "weatherManager"));
        ref("setWeather", () -> {
            ClassFile w = file(types.get("weather"));
            for (ClassFile.Member m : w.methods) {
                List<String> a = ClassFile.arguments(m.desc);
                if (a.size() != 1 || !m.desc.endsWith(")V") || m.isStatic()) continue;
                List<String> kinds = new ArrayList<>();
                for (ClassFile.Member f : w.fields) if (f.isStatic() && f.desc.equals(a.get(0))) kinds.add(f.name);
                if (kinds.size() < 6) continue;
                weather.addAll(kinds);
                return new Ref(m);
            }
            return null;
        });

        // Top speeds: "70 * <speed>" of ships and boats, "0.75 * <speed> / 30" of everything on wheels.
        if (powered != null)
            for (String n : allClasses) {
                ClassFile f = orNull(() -> file(n));
                if (f == null || !powered.equals(f.superName)) continue;
                Ref r = orNull(() -> topSpeed(f));
                if (r != null) topSpeeds.add(r);
            }
    }

    private static Ref topSpeed(ClassFile f) {
        for (ClassFile.Member m : f.methods) {
            List<ClassFile.Insn> c = m.insns();
            for (int i = 0; i + 3 < c.size(); i++) {
                if (!loads(c.get(i + 1)) || !gets(c.get(i + 2)) || !c.get(i + 2).desc.equals("F") || c.get(i + 3).op != 106) continue;
                if (isFloat(c.get(i), 70f) || isFloat(c.get(i), 0.75f) && i + 5 < c.size() && isFloat(c.get(i + 4), 30f) && c.get(i + 5).op == 110) return new Ref(c.get(i + 2));
            }
        }
        return null;
    }
}
