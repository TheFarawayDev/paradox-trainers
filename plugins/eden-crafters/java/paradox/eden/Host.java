package paradox.eden;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.DoubleConsumer;
import java.util.function.DoubleSupplier;

// The in-game half of the Eden Crafters trainer. The loader (../native/loader.cpp) puts these classes
// next to the game's own and hands over the shared block (see "In-game helpers" in
// docs/platform/CHEAT_FILE.md). Paradox writes into the block from outside; everything here runs on the
// game's main thread, once a frame.
public final class Host implements Runnable {
    enum Kind { FLAG, INT, FLOAT, BUTTON, CHOICE }

    // Set up by the loader.
    private static native int redefine(Class<?>[] classes, byte[][] code);
    private static native boolean ready(Class<?> c);
    private static native long clock();

    private static final int STARTING = 0, READY = 1, FAILED = 2;
    private static final int ALIVE = 8, STATE = 16, MESSAGE = 24, MESSAGE_SIZE = 168, LISTS = 192;
    static final int LIST_COUNT = 6, MAX_PER_LIST = 512, SLOT = 32;
    private static final int POINTERS = 0x140, SLOTS = POINTERS + LIST_COUNT * MAX_PER_LIST * 8;

    private static final VarHandle I32 = MethodHandles.byteBufferViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I64 = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);

    private static ByteBuffer block;
    private static long base;

    // One slot Paradox can see: 32 bytes { u64 key, 4-byte value, 4 free, 4-byte value last shown, 12 free }.
    static final class Entry {
        final String id;
        final int list, at;
        final Kind kind;
        BooleanSupplier when;      // null: whenever a world is loaded
        DoubleSupplier get;        // numbers: the live value (null: the number is a setting kept here)
        DoubleConsumer set;
        Runnable run;              // buttons: once; flags: about four times a second while on
        Consumer<Boolean> switched;
        double normal, value;
        boolean on;
        private boolean broken;
        private long lastSeen;

        private Entry(String id, int list, Kind kind, int at) {
            this.id = id;
            this.list = list;
            this.kind = kind;
            this.at = at;
        }

        private int pack(double v) {
            return kind == Kind.FLOAT ? Float.floatToRawIntBits((float) v) : (int) Math.max(Integer.MIN_VALUE, Math.min(Integer.MAX_VALUE, Math.round(v)));
        }

        // Shows a value, unless Paradox wrote one since the last look.
        private void publish(double v) {
            int shown = (int) I32.getVolatile(block, at + 16), next = pack(v);
            if (shown == next) return;
            I32.setVolatile(block, at + 16, next);
            if (!I32.compareAndSet(block, at + 8, shown, next)) I32.setVolatile(block, at + 16, shown);
        }

        // The value Paradox wrote since the last look; NaN when it wrote none.
        private double taken() {
            int now = (int) I32.getVolatile(block, at + 8);
            if (now == (int) I32.getVolatile(block, at + 16)) return Double.NaN;
            I32.setVolatile(block, at + 16, now);
            double v = kind == Kind.FLOAT ? Float.intBitsToFloat(now) : now;
            return Double.isInfinite(v) ? Double.NaN : v;
        }

        int picked() {
            return (int) I32.getVolatile(block, at + 8);
        }

        private boolean pressed() {
            return (int) I32.getAndSet(block, at + 8, 0) != 0;
        }

        // A switched-on toggle writes 1 ten times a second. A 1 that was seen becomes another number, so a
        // toggle ends by itself soon after Paradox stops writing (switched off, closed or crashed).
        private boolean held(long now) {
            int v = (int) I32.getVolatile(block, at + 8);
            if (v != 0 && v != 0xFF) {
                lastSeen = now;
                I32.setVolatile(block, at + 8, 0xFF);
            } else if (v == 0) lastSeen = 0;
            else if (now - lastSeen > 1500) I32.setVolatile(block, at + 8, 0);
            return lastSeen != 0 && now - lastSeen <= 1500;
        }

        boolean shown() {
            if (when == null) return true;
            try {
                return when.getAsBoolean();
            } catch (RuntimeException e) {
                return false;
            }
        }
    }

    private static final List<Entry> entries = new ArrayList<>();
    private static final Map<String, Entry> byId = new HashMap<>();
    private static final List<List<Entry>> visible = new ArrayList<>();

    static long key(String s) {
        long h = 0xCBF29CE484222325L;
        for (byte c : s.getBytes(StandardCharsets.US_ASCII)) h = (h ^ c) * 0x100000001B3L;
        return h;
    }

    static int key32(String s) {
        int h = 0x811C9DC5;
        for (byte c : s.getBytes(StandardCharsets.US_ASCII)) h = (h ^ c) * 0x01000193;
        return h;
    }

    static Entry add(int list, String id, Kind kind) {
        Entry e = new Entry(id, list, kind, SLOTS + entries.size() * SLOT);
        if (byId.put(id, e) != null) throw new IllegalStateException(id);
        if (block != null) I64.setVolatile(block, e.at, key(id));
        entries.add(e);
        return e;
    }

    static Entry find(String id) {
        return byId.get(id);
    }

    static boolean on(String id) {
        return byId.get(id).on;
    }

    static List<Entry> all() {
        return entries;
    }

    // ------------------------------------------------------------------------------------- starting

    private static Object app;
    private static Method post;

    // Called by the loader on a thread of its own. The text of a failure is for the player.
    public static void start(ByteBuffer region, long address) {
        try {
            block = region.order(ByteOrder.LITTLE_ENDIAN);
            base = address;
            if (!Game.find(Host.class.getClassLoader())) {
                fail();
                return;
            }
            change();
            for (int i = 0; i < LIST_COUNT; i++) {
                visible.add(new ArrayList<>());
                I64.setVolatile(block, LISTS + 16 * i, base + POINTERS + i * MAX_PER_LIST * 8L);
                I32.setVolatile(block, LISTS + 16 * i + 8, MAX_PER_LIST);
            }
            Cheats.register();
            Class<?> gdx = Game.type("com/badlogic/gdx/Gdx");
            for (int i = 0; app == null && i < 1200; i++) {
                if (ready(gdx)) app = gdx.getField("app").get(null);
                if (app == null) Thread.sleep(100);
            }
            if (app == null) {
                fail();
                return;
            }
            post = Game.type("com/badlogic/gdx/Application").getMethod("postRunnable", Runnable.class);
            post.invoke(app, new Host());
        } catch (Throwable t) {
            if (block != null) fail();
            report(t);
        }
    }

    private static void change() throws ClassNotFoundException {
        Map<String, byte[]> code = Game.changed();
        Class<?>[] c = new Class<?>[code.size()];
        byte[][] b = new byte[c.length][];
        int n = 0;
        for (Map.Entry<String, byte[]> e : code.entrySet()) {
            c[n] = Game.type(e.getKey());
            b[n++] = e.getValue();
        }
        if (redefine(c, b) == 0) return;
        // One of them was refused: give each a try of its own.
        n = 0;
        for (String name : code.keySet()) {
            if (redefine(new Class<?>[] {c[n]}, new byte[][] {b[n]}) != 0) Game.hooksLost(name);
            n++;
        }
    }

    private static void fail() {
        say(FAILED, "This version of the game is not supported yet.");
    }

    private static int saidState = STARTING;

    private static void say(int state, String message) {
        if (state == saidState) return;
        byte[] text = message.getBytes(StandardCharsets.US_ASCII);
        for (int i = 0; i < MESSAGE_SIZE; i++) block.put(MESSAGE + i, i < Math.min(text.length, MESSAGE_SIZE - 1) ? text[i] : 0);
        I32.setVolatile(block, STATE, state);
        saidState = state;
    }

    private static int reports;

    static void report(Throwable t) {
        if (reports++ >= 20) return;
        Throwable why = t;
        while (why.getCause() != null) why = why.getCause();
        StackTraceElement[] at = why.getStackTrace();
        System.out.println("[Paradox] " + t.getMessage() + ": " + why + (at.length > 0 ? " at " + at[0] : ""));
    }

    // ------------------------------------------------------------------------------------ each frame

    private static boolean connected, playing;
    private static long lastFlags, lastSlow, lastNumbers;

    public void run() {
        try {
            frame(clock());
        } catch (Throwable t) {
            report(t);
        }
        try {
            post.invoke(app, this);
        } catch (Throwable t) {
            report(t);
        }
    }

    private static void guard(Entry e, Runnable r) {
        try {
            r.run();
            e.broken = false;
        } catch (RuntimeException | LinkageError x) {
            if (!e.broken) report(new IllegalStateException(e.id, x));
            e.broken = true;
            if (e.kind == Kind.BUTTON) Cheats.tell("That did not work just now.");
        }
    }

    private static boolean inWorld() {
        Field f = Game.me;
        return ready(f.getDeclaringClass()) && Cheats.look();
    }

    static void frame(long now) {
        boolean here = now - (long) I64.getVolatile(block, ALIVE) < 3000;
        boolean world = inWorld();
        say(READY, "");
        if (connected && !here) settingsBack();
        connected = here;
        playing = world;
        if (now - lastFlags >= 50) {
            lastFlags = now;
            for (Entry e : entries) {
                if (e.kind != Kind.FLAG) continue;
                boolean on = e.held(now) && here && world && e.shown();
                if (on == e.on) continue;
                e.on = on;
                if (e.switched != null) guard(e, () -> e.switched.accept(on));
            }
        }
        if (here) {
            for (Entry e : entries) {
                if (e.kind == Kind.BUTTON) {
                    if (e.pressed() && world && e.shown()) guard(e, e.run);
                } else if (e.kind == Kind.INT || e.kind == Kind.FLOAT) {
                    double v = e.taken();
                    if (Double.isNaN(v)) continue;
                    if (e.get == null) e.value = v;
                    if (e.set != null && world && e.shown()) guard(e, () -> e.set.accept(v));
                }
            }
        }
        if (world) Cheats.everyFrame();
        if (here && world && now - lastSlow >= 250) {
            lastSlow = now;
            for (Entry e : entries) if (e.kind == Kind.FLAG && e.on && e.run != null) guard(e, e.run);
        }
        if (now - lastNumbers >= 400) {
            lastNumbers = now;
            for (Entry e : entries) {
                if (e.kind != Kind.INT && e.kind != Kind.FLOAT) continue;
                if (e.get == null) e.publish(e.value);
                else if (world && e.shown()) guard(e, () -> e.publish(e.get.getAsDouble()));
            }
            rebuild();
        }
    }

    // Paradox went away: every setting goes back to normal.
    private static void settingsBack() {
        for (Entry e : entries) {
            if (e.get != null || e.kind != Kind.INT && e.kind != Kind.FLOAT || e.value == e.normal) continue;
            e.value = e.normal;
            e.publish(e.normal);
            if (e.set != null) guard(e, () -> e.set.accept(e.normal));
        }
    }

    // The lists hold only what can be used right now; Paradox shows the rest as not available.
    private static void rebuild() {
        for (int i = 0; i < LIST_COUNT; i++) {
            List<Entry> next = new ArrayList<>();
            if (playing) for (Entry e : entries) if (e.list == i && e.shown()) next.add(e);
            if (next.equals(visible.get(i))) continue;
            visible.set(i, next);
            int p = POINTERS + i * MAX_PER_LIST * 8;
            for (int k = 0; k < next.size(); k++) I64.setVolatile(block, p + 8 * k, base + next.get(k).at);
            I32.setVolatile(block, LISTS + 16 * i + 12, next.size());
        }
    }
}
