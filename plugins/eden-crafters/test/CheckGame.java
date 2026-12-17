package paradox.eden;

import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Path;
import java.util.Map;

// For work on the helper: checks it against a copy of the game's own jar, without starting the game.
// Every hidden name must be found, every hook must fit, and Java must accept each changed class.
//   java -cp <classes> paradox.eden.CheckGame <a copy of the game's jar, named *.jar>
public final class CheckGame {
    private static final class Changed extends URLClassLoader {
        private final Map<String, byte[]> code;

        Changed(URL[] jars, Map<String, byte[]> code) {
            super(jars, CheckGame.class.getClassLoader());
            this.code = code;
        }

        @Override
        protected Class<?> findClass(String name) throws ClassNotFoundException {
            byte[] b = code.get(name.replace('.', '/'));
            return b == null ? super.findClass(name) : defineClass(name, b, 0, b.length);
        }
    }

    public static void main(String[] a) throws Exception {
        URL[] jars = {Path.of(a[0]).toUri().toURL()};
        int bad = 0;
        try (URLClassLoader game = new URLClassLoader(jars, CheckGame.class.getClassLoader())) {
            if (!Game.find(game)) throw new IllegalStateException("the game was not recognized");
            Map<String, byte[]> code = Game.changed();
            Game.names.types.forEach((k, v) -> System.out.println(k + " = " + v.replace(Names.G, "")));
            Game.names.refs.forEach((k, v) -> System.out.println(k + " = " + v));
            System.out.println("top speeds = " + Game.topSpeeds.size() + ", weather = " + Game.weather.size() + ", changed classes = " + code.size());
            System.out.println("hooks missing: " + Game.missing);
            bad += Game.missing.size();
            for (java.lang.reflect.Field f : Game.class.getDeclaredFields())
                if ((f.getType() == java.lang.reflect.Field.class || f.getType() == java.lang.reflect.Method.class) && f.get(null) == null) {
                    System.out.println("not found: " + f.getName());
                    bad++;
                }
            for (java.lang.reflect.Field f : Hooks.class.getDeclaredFields())
                if (f.getType() == java.lang.reflect.Field.class && f.get(null) == null) {
                    System.out.println("not found: " + f.getName());
                    bad++;
                }
            try (Changed changed = new Changed(jars, code)) {
                for (String n : code.keySet()) {
                    String how = "fine";
                    try {
                        Class.forName(n.replace('/', '.'), true, changed);
                    } catch (VerifyError | ClassFormatError e) {
                        how = "REFUSED: " + e.getMessage();
                        bad++;
                    } catch (Throwable e) {
                        how = "fine (cannot start without the game: " + e.getClass().getSimpleName() + ")";
                    }
                    System.out.println(n.replace(Names.G, "") + ": " + how);
                }
            }
        }
        System.out.println(bad == 0 ? "all good" : bad + " problems");
        System.exit(bad == 0 ? 0 : 1);
    }
}
