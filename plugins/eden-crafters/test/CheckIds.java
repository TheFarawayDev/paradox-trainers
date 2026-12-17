package paradox.eden;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The cheat file and the helper must name the same values, of the same kind, in the same list.
//   java -cp <helper.jar>;<checks> paradox.eden.CheckIds games/eden-crafters/trainer.json
public final class CheckIds {
    private static int wrong;

    private static void wrong(String what) {
        wrong++;
        System.err.println(what);
    }

    private static String text(String from, String name) {
        Matcher m = Pattern.compile("\"" + name + "\": \"([^\"]*)\"").matcher(from);
        return m.find() ? m.group(1) : "";
    }

    public static void main(String[] a) throws Exception {
        Cheats.register();
        Map<String, Host.Entry> helper = new HashMap<>();
        for (Host.Entry e : Host.all()) helper.put(e.id, e);
        String file = Files.readString(Path.of(a[0]));
        int cut = file.indexOf("\"cheats\": [");
        Map<String, String[]> values = new HashMap<>();
        Matcher m = Pattern.compile("\"(\\w+)\": \\{\"type\": \"(\\w+)\", \"address\": \"([^\"]+)\"}").matcher(file.substring(0, cut));
        while (m.find()) values.put(m.group(1), new String[] {m.group(2), m.group(3)});
        Set<String> used = new HashSet<>();
        for (String cheat : file.substring(cut).split("\\n    \\{")) {
            String id = text(cheat, "value");
            if (id.isEmpty()) continue;
            used.add(id);
            Host.Entry e = helper.get(id);
            String[] v = values.get(id);
            if (e == null || v == null) {
                wrong((e == null ? "not in the helper: " : "has no value: ") + id);
                continue;
            }
            String control = text(cheat, "control");
            Host.Kind kind = control.equals("toggle") ? Host.Kind.FLAG : control.equals("button") ? Host.Kind.BUTTON : control.equals("select") ? Host.Kind.CHOICE
                : v[0].equals("f32") ? Host.Kind.FLOAT : Host.Kind.INT;
            if (kind != e.kind) wrong(id + ": " + kind + " in the cheat file, " + e.kind + " in the helper");
            String at = String.format("find([paradox_eden_crafters.dll+0x28]+0x%X, 8, 0, 0xFFFFFFFFFFFFFFFF, 0x%016X)+8", 0xC0 + 16 * e.list, Host.key(id));
            if (!v[1].equals(at)) wrong(id + ": its address should be " + at);
        }
        for (String id : helper.keySet()) if (!used.contains(id)) wrong("not in the cheat file: " + id);
        System.out.println(used.size() + " cheats, " + helper.size() + " values in the helper, " + wrong + " wrong");
        System.exit(wrong == 0 && !used.isEmpty() ? 0 : 1);
    }
}
