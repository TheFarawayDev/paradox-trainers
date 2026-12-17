package paradox.eden;

import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.util.List;
import net.osaris.alchemist.descriptors.Container;

// Loads the real DLL into this Java program. There is no game behind the stand-in class, so the helper
// must start and say so; then its way of changing running code is tried on the stand-in. The helper's
// classes are not on the class path: they can only come out of the DLL.
//   java -cp <checks> paradox.eden.CheckStart <paradox_eden_crafters.dll>
public final class CheckStart {
    private static int wrong;

    private static void check(boolean ok, String what) {
        if (ok) return;
        wrong++;
        System.err.println("wrong: " + what);
    }

    public static void main(String[] a) throws Exception {
        Container c = new Container();
        // Warm enough for Java to have compiled the code that is about to change.
        float sum = 0;
        for (int i = 0; i < 200000; i++) sum += c.askCraft(i, c) + (c.useOxygen(i) ? 1 : 0);
        check(sum > 0, "the stand-in itself");
        System.load(a[0]);
        Class<?> host = null;
        for (int i = 0; host == null && i < 300; i++) {
            Thread.sleep(100);
            try {
                host = Class.forName("paradox.eden.Host");
            } catch (ClassNotFoundException e) {
                // not yet
            }
        }
        if (host == null) throw new IllegalStateException("the helper did not arrive");
        Field f = host.getDeclaredField("block");
        f.setAccessible(true);
        ByteBuffer block = null;
        for (int i = 0; i < 300 && (block == null || block.get(16) == 0); i++) {
            Thread.sleep(100);
            block = (ByteBuffer) f.get(null);
        }
        check(block != null && block.get(16) == 2, "a program that is not the game is turned away");
        StringBuilder why = new StringBuilder();
        for (int i = 24; block != null && block.get(i) != 0; i++) why.append((char) block.get(i));
        check(why.toString().equals("This version of the game is not supported yet."), "the reason: " + why);
        change(c);
        System.out.println(wrong == 0 ? "all good" : wrong + " wrong");
        System.exit(wrong == 0 ? 0 : 1);
    }

    private static void change(Container c) throws Exception {
        byte[] code;
        try (InputStream in = Container.class.getResourceAsStream("Container.class")) {
            code = in.readAllBytes();
        }
        ClassFile file = new ClassFile(code);
        code = file.patched(List.of(
            new ClassFile.Patch(file.method("useOxygen", "(F)Z"), "power", 'T', null),
            new ClassFile.Patch(file.method("askCraft", "(FLjava/lang/Object;)F"), "craftTime", '1', null),
            new ClassFile.Patch(file.method("requestConsumeElement", "(I)V"), "consume", 'V', null),
            new ClassFile.Patch(file.method("getMaxPerSlot", "(Lnet/osaris/alchemist/descriptors/Container;)I"), "stacks", 'I', "stackSize")));
        Method redefine = Host.class.getDeclaredMethod("redefine", Class[].class, byte[][].class);
        redefine.setAccessible(true);
        check((int) redefine.invoke(null, new Class<?>[] {Container.class}, new byte[][] {code}) == 0, "Java takes the changed class");
        Hooks.owner = Container.class.getField("entity");

        check(!c.useOxygen(1) && c.useOxygen(500), "off: useOxygen as before");
        check(c.askCraft(2, c) == 3, "off: askCraft as before");
        c.requestConsumeElement(5);
        check(Container.damaged == 5, "off: requestConsumeElement as before");
        check(Container.getMaxPerSlot(c) == 100, "off: getMaxPerSlot as before");

        Hooks.me = c;
        Hooks.suitPower = Hooks.keepConsumables = Hooks.bigStacks = true;
        Hooks.stack = 5000;
        check(c.useOxygen(1), "on: answered for the player");
        c.requestConsumeElement(5);
        check(Container.damaged == 5, "on: nothing used up");
        check(Container.getMaxPerSlot(c) == 5000, "on: bigger stacks");
        Hooks.producing = Progress.class.getField("producing");
        c.entity = null;
        check(!c.useOxygen(1), "on: not for anyone else");
        c.entity = c;
    }

    public static final class Progress {
        public float producing;
    }
}
