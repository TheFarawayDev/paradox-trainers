package paradox.eden;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

// A compiled class as the game ships it: enough of the format to read the code of a method and to put
// a few instructions in front of it.
final class ClassFile {
    static final class Insn {
        int pos, op, size;
        String owner = "", name = "", desc = "";  // fields, methods; classes are in name
        Object value;                             // a constant pushed by ldc and its short forms
    }

    static final class Member {
        ClassFile in;
        int access;
        String name, desc;
        int at, code = -1, codeSize;              // at: the method's first byte; code: its Code attribute's body
        private List<Insn> insns;

        boolean isStatic() {
            return (access & 8) != 0;
        }

        List<Insn> insns() {
            if (insns == null) insns = in.decode(this);
            return insns;
        }
    }

    final byte[] data;
    private final ByteBuffer b;
    private final int[] cp;
    private final int cpEnd;
    final int cpCount;
    final String name, superName;
    final List<Member> fields = new ArrayList<>(), methods = new ArrayList<>();
    private final int methodsAt, methodsEnd;

    ClassFile(byte[] bytes) {
        data = bytes;
        b = ByteBuffer.wrap(bytes);
        if (b.getInt(0) != 0xCAFEBABE) throw new IllegalArgumentException("not a class");
        cpCount = u2(8);
        cp = new int[cpCount];
        int p = 10;
        for (int i = 1; i < cpCount; i++) {
            cp[i] = p;
            switch (data[p]) {
                case 1: p += 3 + u2(p + 1); break;
                case 3: case 4: case 9: case 10: case 11: case 12: case 17: case 18: p += 5; break;
                case 5: case 6: p += 9; i++; break;
                case 7: case 8: case 16: case 19: case 20: p += 3; break;
                case 15: p += 4; break;
                default: throw new IllegalArgumentException("constant " + data[p]);
            }
        }
        cpEnd = p;
        name = className(u2(p + 2));
        superName = u2(p + 4) == 0 ? null : className(u2(p + 4));
        p += 8 + 2 * u2(p + 6);
        p = members(p, fields);
        methodsAt = p;
        methodsEnd = members(p, methods);
    }

    int u2(int p) {
        return b.getShort(p) & 0xFFFF;
    }

    String utf(int i) {
        int p = cp[i];
        return new String(data, p + 3, u2(p + 1), StandardCharsets.UTF_8);
    }

    private String className(int i) {
        return utf(u2(cp[i] + 1));
    }

    private int members(int p, List<Member> out) {
        int n = u2(p);
        p += 2;
        for (int i = 0; i < n; i++) {
            Member m = new Member();
            m.in = this;
            m.at = p;
            m.access = u2(p);
            m.name = utf(u2(p + 2));
            m.desc = utf(u2(p + 4));
            int attrs = u2(p + 6);
            p += 8;
            for (int k = 0; k < attrs; k++) {
                if (utf(u2(p)).equals("Code")) {
                    m.code = p + 6;
                    m.codeSize = b.getInt(p + 10);
                }
                p += 6 + b.getInt(p + 2);
            }
            out.add(m);
        }
        return p;
    }

    private static int size(byte[] d, int base, int pos) {
        int op = d[base + pos] & 0xFF;
        ByteBuffer w = ByteBuffer.wrap(d);
        if (op == 170) {
            int p = (pos + 4) & ~3;
            return p + 12 + 4 * (w.getInt(base + p + 8) - w.getInt(base + p + 4) + 1) - pos;
        }
        if (op == 171) {
            int p = (pos + 4) & ~3;
            return p + 8 + 8 * w.getInt(base + p + 4) - pos;
        }
        if (op == 196) return (d[base + pos + 1] & 0xFF) == 132 ? 6 : 4;
        if (op <= 15 || op >= 26 && op <= 53 || op >= 59 && op <= 131 || op >= 133 && op <= 152 || op >= 172 && op <= 177
            || op == 190 || op == 191 || op == 194 || op == 195) return 1;
        if (op == 16 || op == 18 || op >= 21 && op <= 25 || op >= 54 && op <= 58 || op == 169 || op == 188) return 2;
        if (op == 17 || op == 19 || op == 20 || op == 132 || op >= 153 && op <= 168 || op >= 178 && op <= 184 || op == 187
            || op == 189 || op == 192 || op == 193 || op == 198 || op == 199) return 3;
        if (op == 197) return 4;
        if (op == 185 || op == 186 || op == 200 || op == 201) return 5;
        throw new IllegalArgumentException("opcode " + op);
    }

    private List<Insn> decode(Member m) {
        List<Insn> out = new ArrayList<>();
        if (m.code < 0) return out;
        int base = m.code + 8;
        for (int p = 0; p < m.codeSize; ) {
            Insn i = new Insn();
            i.pos = p;
            i.op = data[base + p] & 0xFF;
            i.size = size(data, base, p);
            int at = base + p + 1;
            if (i.op >= 178 && i.op <= 185) ref(i, u2(at));
            else if (i.op == 187 || i.op == 189 || i.op == 192 || i.op == 193) i.name = className(u2(at));
            else if (i.op == 18) constant(i, data[at] & 0xFF);
            else if (i.op == 19 || i.op == 20) constant(i, u2(at));
            else if (i.op >= 2 && i.op <= 8) i.value = i.op - 3;
            else if (i.op >= 11 && i.op <= 13) i.value = (float) (i.op - 11);
            else if (i.op == 16) i.value = (int) data[at];
            else if (i.op == 17) i.value = (int) b.getShort(at);
            out.add(i);
            p += i.size;
        }
        return out;
    }

    private void ref(Insn i, int c) {
        int p = cp[c], nt = cp[u2(p + 3)];
        i.owner = className(u2(p + 1));
        i.name = utf(u2(nt + 1));
        i.desc = utf(u2(nt + 3));
    }

    private void constant(Insn i, int c) {
        int p = cp[c];
        switch (data[p]) {
            case 3: i.value = b.getInt(p + 1); break;
            case 4: i.value = b.getFloat(p + 1); break;
            case 5: i.value = b.getLong(p + 1); break;
            case 6: i.value = b.getDouble(p + 1); break;
            case 8: i.value = utf(u2(p + 1)); break;
            default: break;
        }
    }

    Member method(String name, String desc) {
        for (Member m : methods)
            if (m.name.equals(name) && (desc == null || m.desc.equals(desc))) return m;
        return null;
    }

    // ------------------------------------------------------------------------------------- patching

    // What goes in front of a method: a call of a static method of Hooks with the method's own arguments
    // (objects as Object). What the call decides depends on `then`.
    static final class Patch {
        final Member to;
        final String hook;
        final char then;    // 'V' return at once, 'T' true, '0' 0 as a float, 'I'/'F' what Hooks.<value>() says: when the hook returned true
                            // 'C' nothing (the hook has done its work), 'S' the same with only the object itself,
                            // '1'..'9' the hook's result becomes that argument
        final String value;

        Patch(Member to, String hook, char then, String value) {
            this.to = to;
            this.hook = hook;
            this.then = then;
            this.value = value;
        }
    }

    static List<String> arguments(String desc) {
        List<String> out = new ArrayList<>();
        for (int p = 1; desc.charAt(p) != ')'; ) {
            int s = p;
            while (desc.charAt(p) == '[') p++;
            p = desc.charAt(p) == 'L' ? desc.indexOf(';', p) + 1 : p + 1;
            out.add(desc.substring(s, p));
        }
        return out;
    }

    // The Hooks method a patch calls, by its descriptor.
    static String hookDesc(Patch p) {
        StringBuilder s = new StringBuilder("(");
        if (!p.to.isStatic()) s.append("Ljava/lang/Object;");
        if (p.then == 'S') return s.append(")V").toString();
        List<String> args = arguments(p.to.desc);
        for (String a : args) s.append(a.length() > 1 ? "Ljava/lang/Object;" : a);
        s.append(')');
        if (p.then == 'C') s.append('V');
        else if (Character.isDigit(p.then) && p.then != '0') s.append(args.get(p.then - '1'));
        else s.append('Z');
        return s.toString();
    }

    private final class Pool {
        final ByteArrayOutputStream extra = new ByteArrayOutputStream();
        int next = cpCount;

        int add(int... bytes) {
            for (int x : bytes) extra.write(x);
            return next++;
        }

        int text(String s) {
            for (int i = 1; i < cpCount; i++)
                if (cp[i] != 0 && data[cp[i]] == 1 && utf(i).equals(s)) return i;
            byte[] t = s.getBytes(StandardCharsets.UTF_8);
            int[] e = new int[3 + t.length];
            e[0] = 1;
            e[1] = t.length >> 8;
            e[2] = t.length;
            for (int i = 0; i < t.length; i++) e[3 + i] = t[i];
            return add(e);
        }

        int call(String owner, String name, String desc) {
            int o = text(owner), c = add(7, o >> 8, o);
            int n = text(name), d = text(desc), nt = add(12, n >> 8, n, d >> 8, d);
            return add(10, c >> 8, c, nt >> 8, nt);
        }
    }

    private static void w2(ByteArrayOutputStream o, int v) {
        o.write(v >> 8);
        o.write(v);
    }

    private static void w4(ByteArrayOutputStream o, int v) {
        w2(o, v >>> 16);
        w2(o, v);
    }

    static final String HOOKS = "paradox/eden/Hooks";

    byte[] patched(List<Patch> patches) {
        Pool pool = new Pool();
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        body.write(data, methodsAt, 2);
        for (Member m : methods) {
            List<Patch> mine = new ArrayList<>();
            for (Patch p : patches)
                if (p.to.name.equals(m.name) && p.to.desc.equals(m.desc)) mine.add(p);
            int end = end(m);
            if (mine.isEmpty()) {
                body.write(data, m.at, end - m.at);
                continue;
            }
            if (m.code < 0) throw new IllegalArgumentException("no code");
            body.write(data, m.at, 8);
            int p = m.at + 8;
            for (int k = u2(m.at + 6); k > 0; k--) {
                int size = 6 + b.getInt(p + 2);
                if (p + 6 == m.code) {
                    byte[] code = code(m, mine, pool);
                    body.write(data, p, 2);
                    w4(body, code.length);
                    body.write(code, 0, code.length);
                } else body.write(data, p, size);
                p += size;
            }
        }
        body.write(data, methodsEnd, data.length - methodsEnd);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(data, 0, 8);
        w2(out, pool.next);
        out.write(data, 10, cpEnd - 10);
        out.writeBytes(pool.extra.toByteArray());
        out.write(data, cpEnd, methodsAt - cpEnd);
        out.writeBytes(body.toByteArray());
        return out.toByteArray();
    }

    private int end(Member m) {
        int p = m.at + 8;
        for (int k = u2(m.at + 6); k > 0; k--) p += 6 + b.getInt(p + 2);
        return p;
    }

    private static int slots(String type) {
        return type.equals("J") || type.equals("D") ? 2 : 1;
    }

    private static void local(ByteArrayOutputStream o, int op, int slot) {
        o.write(op);
        o.write(slot);
    }

    private static int loadOp(String type) {
        switch (type.charAt(0)) {
            case 'J': return 22;
            case 'F': return 23;
            case 'D': return 24;
            case 'L': case '[': return 25;
            default: return 21;
        }
    }

    private byte[] code(Member m, List<Patch> patches, Pool pool) {
        ByteArrayOutputStream pre = new ByteArrayOutputStream();
        List<Integer> frames = new ArrayList<>();
        int stack = u2(m.code);
        List<String> args = arguments(m.desc);
        for (Patch p : patches) {
            int slot = 0, used = 0;
            if (!m.isStatic()) {
                local(pre, 25, 0);
                slot = used = 1;
            }
            int[] at = new int[args.size()];
            for (int i = 0; i < at.length; i++) {
                at[i] = slot;
                if (p.then != 'S') local(pre, loadOp(args.get(i)), slot);
                slot += slots(args.get(i));
                used = slot;
            }
            int call = pool.call(HOOKS, p.hook, hookDesc(p));
            pre.write(184);
            w2(pre, call);
            stack = Math.max(stack, Math.max(used, 2));
            if (p.then == 'C' || p.then == 'S') continue;
            if (p.then != '0' && Character.isDigit(p.then)) {
                int i = p.then - '1';
                local(pre, loadOp(args.get(i)) + 33, at[i]);
                continue;
            }
            ByteArrayOutputStream ret = new ByteArrayOutputStream();
            switch (p.then) {
                case 'V': ret.write(177); break;
                case 'T': ret.write(4); ret.write(172); break;
                case '0': ret.write(11); ret.write(174); break;
                case 'I': ret.write(184); w2(ret, pool.call(HOOKS, p.value, "()I")); ret.write(172); break;
                case 'F': ret.write(184); w2(ret, pool.call(HOOKS, p.value, "()F")); ret.write(174); break;
                default: throw new IllegalArgumentException("patch " + p.then);
            }
            pre.write(153);                     // ifeq: on to the rest
            w2(pre, 3 + ret.size());
            pre.writeBytes(ret.toByteArray());
            frames.add(pre.size());
            pre.write(0);                       // a nop, so that no two frames share a place
        }
        while (pre.size() % 4 != 0) pre.write(0);
        int n = pre.size(), p = m.code + 8 + m.codeSize;
        if (n + m.codeSize > 0xFFFF) throw new IllegalArgumentException("too long");

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        w2(out, stack);
        w2(out, u2(m.code + 2));
        w4(out, n + m.codeSize);
        out.writeBytes(pre.toByteArray());
        out.write(data, m.code + 8, m.codeSize);
        int traps = u2(p);
        w2(out, traps);
        p += 2;
        for (int i = 0; i < traps; i++, p += 8) {
            w2(out, u2(p) + n);
            w2(out, u2(p + 2) + n);
            w2(out, u2(p + 4) + n);
            w2(out, u2(p + 6));
        }
        ByteArrayOutputStream attrs = new ByteArrayOutputStream();
        int count = 0;
        boolean framed = false;
        for (int k = u2(p), q = p + 2; k > 0; k--) {
            String what = utf(u2(q));
            int size = b.getInt(q + 2);
            if (what.equals("StackMapTable")) {
                frames(attrs, u2(q), q + 6, frames, n);
                framed = true;
                count++;
            } else if (what.equals("LineNumberTable") || what.startsWith("LocalVariable")) {
                attrs.write(data, q, 8);
                int each = what.equals("LineNumberTable") ? 4 : 10;
                for (int i = 0, r = q + 8; i < u2(q + 6); i++, r += each) {
                    w2(attrs, u2(r) + n);
                    attrs.write(data, r + 2, each - 2);
                }
                count++;
            }
            q += 6 + size;
        }
        if (!framed && !frames.isEmpty()) {
            frames(attrs, pool.text("StackMapTable"), -1, frames, n);
            count++;
        }
        w2(out, count);
        out.writeBytes(attrs.toByteArray());
        return out.toByteArray();
    }

    // The frames of the new front, then the old ones: the first keeps its place by a new distance.
    private void frames(ByteArrayOutputStream attrs, int nameIndex, int p, List<Integer> added, int shift) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        int old = p < 0 ? 0 : u2(p), last = -1;
        w2(o, old + added.size());
        for (int at : added) {
            int delta = at - last - 1;
            if (delta < 64) o.write(delta);
            else {
                o.write(251);
                w2(o, delta);
            }
            last = at;
        }
        p += 2;
        for (int i = 0; i < old; i++) {
            int tag = data[p] & 0xFF, delta;
            if (tag < 64) delta = tag;
            else if (tag < 128) delta = tag - 64;
            else delta = u2(p + 1);
            p += tag < 128 ? 1 : 3;
            if (i == 0) delta = shift + delta - last - 1;
            if (tag < 64 || tag == 251) {
                if (delta < 64 && tag != 251) o.write(delta);
                else {
                    o.write(251);
                    w2(o, delta);
                }
            } else if (tag < 128 || tag == 247) {
                if (delta < 64 && tag != 247) o.write(64 + delta);
                else {
                    o.write(247);
                    w2(o, delta);
                }
                p = types(o, p, 1, shift);
            } else {
                o.write(tag);
                w2(o, delta);
                if (tag == 255) {
                    for (int part = 0; part < 2; part++) {
                        int n = u2(p);
                        w2(o, n);
                        p = types(o, p + 2, n, shift);
                    }
                } else if (tag > 251) p = types(o, p, tag - 251, shift);
            }
        }
        w2(attrs, nameIndex);
        w4(attrs, o.size());
        attrs.writeBytes(o.toByteArray());
    }

    private int types(ByteArrayOutputStream o, int p, int n, int shift) {
        for (; n > 0; n--) {
            int t = data[p];
            o.write(t);
            if (t == 7) w2(o, u2(p + 1));
            else if (t == 8) w2(o, u2(p + 1) + shift);
            p += t == 7 || t == 8 ? 3 : 1;
        }
        return p;
    }
}
