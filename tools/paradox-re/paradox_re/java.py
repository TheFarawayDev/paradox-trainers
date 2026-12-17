"""Java games: read the classes in a jar (static, read only).

Java compiles a game's code while it runs, so there is nothing on disk for signatures. What is there
are the classes, with names, shapes and the text they use. They are what an in-game helper needs
(plugins/eden-crafters is one), also when the names were hidden and change with every build: look for
what a class does, its texts and the members that kept their names.

    paradox-re java info    --jar PATH|--exe PATH          the game's jar, packages and hidden names
    paradox-re java find    --jar PATH WORD [WORD...]      classes, members and texts with a word in them
    paradox-re java show    --jar PATH CLASS [--code]      one class; --code: what each method touches
    paradox-re java uses    --jar PATH CLASS.MEMBER        where a field or method is used
    paradox-re java compare --jar OLD --with NEW CLASS     members of a class that moved between builds
"""
from __future__ import annotations

import os
import re
import struct
import zipfile
from dataclasses import dataclass, field

from .util import ParadoxError

MAX_CLASS = 16 << 20
# Libraries a game brings along; left out unless asked for.
LIBRARIES = ("java/", "javax/", "sun/", "com/sun/", "kotlin/", "kotlinx/", "scala/", "org/lwjgl/", "com/badlogic/", "com/google/", "org/apache/",
             "org/objectweb/", "com/esotericsoftware/", "com/codedisaster/", "com/kotcrab/", "io/netty/", "org/slf4j/", "it/unimi/")


class JavaError(ParadoxError):
    pass


@dataclass
class Use:
    op: str               # get, put, call, text, number
    owner: str = ""
    name: str = ""
    desc: str = ""

    def __str__(self) -> str:
        return "%s %s" % (self.op, self.name) if not self.owner else "%s %s.%s %s" % (self.op, self.owner, self.name, self.desc)


@dataclass
class Member:
    access: int
    name: str
    desc: str
    code: bytes = b""

    @property
    def static(self) -> bool:
        return bool(self.access & 8)


@dataclass
class ClassInfo:
    name: str = ""
    base: str = ""
    access: int = 0
    interfaces: list[str] = field(default_factory=list)
    fields: list[Member] = field(default_factory=list)
    methods: list[Member] = field(default_factory=list)
    pool: list = field(default_factory=list)

    def texts(self) -> list[str]:
        return [self.pool[c[1]][1] for c in self.pool if c and c[0] == 8]


# Bytes each instruction has after its opcode; -1: tableswitch, lookupswitch and wide.
_SIZES = [0] * 202
for _size, _ops in ((1, [16, 18, *range(21, 26), *range(54, 59), 169, 188]), (3, [197]), (4, [185, 186, 200, 201]), (-1, [170, 171, 196]),
                    (2, [17, 19, 20, 132, *range(153, 169), *range(178, 185), 187, 189, 192, 193, 198, 199])):
    for _op in _ops:
        _SIZES[_op] = _size
_OPS = {178: "get", 180: "get", 179: "put", 181: "put", 182: "call", 183: "call", 184: "call", 185: "call"}


def _text(b: bytes) -> str:
    return b.replace(b"\xc0\x80", b"\0").decode("utf-8", "surrogatepass" if b"\xed" in b else "replace")


def read_class(b: bytes) -> ClassInfo:
    try:
        return _read_class(b)
    except (struct.error, IndexError, UnicodeDecodeError, TypeError) as e:
        raise JavaError("not a readable Java class: %s" % e) from None


def _read_class(b: bytes) -> ClassInfo:
    if b[:4] != b"\xca\xfe\xba\xbe":
        raise JavaError("not a Java class")
    u2 = lambda o: struct.unpack_from(">H", b, o)[0]
    u4 = lambda o: struct.unpack_from(">I", b, o)[0]
    n, o = u2(8), 10
    pool: list = [None] * n
    i = 1
    while i < n:
        t = b[o]
        if t == 1:
            size = u2(o + 1)
            pool[i] = (1, _text(b[o + 3:o + 3 + size]))
            o += 3 + size
        elif t in (3, 4):
            pool[i] = (t, struct.unpack_from(">i" if t == 3 else ">f", b, o + 1)[0])
            o += 5
        elif t in (5, 6):
            pool[i] = (t, struct.unpack_from(">q" if t == 5 else ">d", b, o + 1)[0])
            o += 9
            i += 1
        elif t in (7, 8, 16, 19, 20):
            pool[i] = (t, u2(o + 1))
            o += 3
        elif t in (9, 10, 11, 12, 17, 18):
            pool[i] = (t, u2(o + 1), u2(o + 3))
            o += 5
        elif t == 15:
            pool[i] = (t, b[o + 1], u2(o + 2))
            o += 4
        else:
            raise JavaError("unknown constant %d" % t)
        i += 1
    c = ClassInfo(pool=pool, access=u2(o))
    name = lambda k: pool[pool[k][1]][1] if k else ""
    c.name, c.base = name(u2(o + 2)), name(u2(o + 4))
    count = u2(o + 6)
    c.interfaces = [name(u2(o + 8 + 2 * k)) for k in range(count)]
    o += 8 + 2 * count
    for into in (c.fields, c.methods):
        count, o = u2(o), o + 2
        for _ in range(count):
            m = Member(u2(o), pool[u2(o + 2)][1], pool[u2(o + 4)][1])
            attributes, o = u2(o + 6), o + 8
            for _ in range(attributes):
                if pool[u2(o)][1] == "Code":
                    m.code = b[o + 14:o + 14 + u4(o + 10)]
                o += 6 + u4(o + 2)
            into.append(m)
    return c


def uses(c: ClassInfo, m: Member) -> list[Use]:
    """What a method touches, in order: fields, methods, texts and numbers."""
    out: list[Use] = []
    b, p = m.code, 0
    while p < len(b):
        op = b[p]
        if op >= len(_SIZES):
            break
        size = _SIZES[op]
        if op in _OPS:
            k = c.pool[b[p + 1] << 8 | b[p + 2]]
            nt = c.pool[k[2]]
            out.append(Use(_OPS[op], c.pool[c.pool[k[1]][1]][1], c.pool[nt[1]][1], c.pool[nt[2]][1]))
        elif op in (18, 19, 20):
            k = c.pool[b[p + 1] if op == 18 else b[p + 1] << 8 | b[p + 2]]
            if k[0] == 8:
                out.append(Use("text", name=repr(c.pool[k[1]][1])))
            elif k[0] in (3, 4, 5, 6):
                out.append(Use("number", name="%.7g" % k[1] if k[0] in (4, 6) else str(k[1])))
        elif op in (16, 17):
            out.append(Use("number", name=str(struct.unpack_from(">b" if op == 16 else ">h", b, p + 1)[0])))
        if size < 0:
            if op == 196:
                size = 5 if b[p + 1] == 132 else 3
            else:
                q = (p + 4) & ~3
                if op == 170:
                    low, high = struct.unpack_from(">ii", b, q + 4)
                    end = q + 12 + 4 * (high - low + 1)
                else:
                    end = q + 8 + 8 * struct.unpack_from(">i", b, q + 4)[0]
                size = end - p - 1
        p += 1 + size
    return out


# ------------------------------------------------------------------------------------------- jars
class Jar:
    def __init__(self, path: str):
        self.path = path
        try:
            self.zip = zipfile.ZipFile(path)
        except (OSError, zipfile.BadZipFile) as e:
            raise JavaError("cannot read %s: %s" % (path, e)) from None
        self.names = [n[:-6] for n in self.zip.namelist() if n.endswith(".class") and not n.startswith("META-INF/")]
        self._read: dict[str, ClassInfo] = {}

    def __enter__(self) -> "Jar":
        return self

    def __exit__(self, *_) -> None:
        self.zip.close()

    def own(self, everything: bool = False) -> list[str]:
        return [n for n in self.names if everything or not n.startswith(LIBRARIES)]

    def read(self, name: str) -> ClassInfo:
        if name not in self._read:
            try:
                info = self.zip.getinfo(name + ".class")
            except KeyError:
                raise JavaError("no class %s in %s" % (name, os.path.basename(self.path))) from None
            if info.file_size > MAX_CLASS:
                raise JavaError("%s is too large" % name)
            self._read[name] = read_class(self.zip.read(info))
        return self._read[name]

    def resolve(self, name: str) -> str:
        """A full name, or the end of one that only one class has."""
        n = name.replace(".", "/")
        if n in self.names:
            return n
        hits = [x for x in self.names if x.endswith("/" + n)]
        hits = [x for x in hits if not x.startswith(LIBRARIES)] or hits
        if len(hits) == 1:
            return hits[0]
        raise JavaError("no class %s" % name if not hits else "%s could be %s" % (name, ", ".join(hits[:6])))

    def manifest(self) -> str:
        try:
            text = self.zip.read("META-INF/MANIFEST.MF").decode("utf-8", "replace")
        except KeyError:
            return ""
        m = re.search(r"^Main-Class: *(\S+)", text, re.M)
        return m.group(1) if m else ""


def find_jars(folder: str, depth: int = 2) -> list[str]:
    """Archives with classes in a game's folder, the largest first. Some have no .jar in their name."""
    out = []
    base = folder.rstrip("\\/").count(os.sep)
    for d, dirs, files in os.walk(folder):
        dirs[:] = [] if d.count(os.sep) - base >= depth else [x for x in dirs if x.lower() not in ("jre", "jre32", "jdk", "runtime")]
        for f in files:
            p = os.path.join(d, f)
            try:
                with open(p, "rb") as h:
                    if h.read(4) != b"PK\3\4":
                        continue
                with zipfile.ZipFile(p) as z:
                    n = sum(1 for x in z.namelist() if x.endswith(".class"))
                if n:
                    out.append((-n, p))
            except (OSError, zipfile.BadZipFile):
                continue
    return [p for _, p in sorted(out)]


def hidden_share(names: list[str]) -> float:
    """How many of the classes have made-up names of one to three letters."""
    last = [n.rsplit("/", 1)[-1].split("$")[0] for n in names]
    return sum(1 for x in last if re.fullmatch(r"[A-Za-z]{1,3}", x)) / len(last) if last else 0.0


def compare(old: ClassInfo, new: ClassInfo) -> list[tuple[Member, Member | None]]:
    """Members of the old class with a new name: same place and shape in the new one."""
    out = []
    for a, b in ((old.fields, new.fields), (old.methods, new.methods)):
        have = {(m.name, m.desc) for m in b}
        for i, m in enumerate(a):
            if (m.name, m.desc) in have:
                continue
            same = b[i] if len(a) == len(b) and b[i].access == m.access and len(b[i].code) == len(m.code) else None
            out.append((m, same))
    return out


# ---------------------------------------------------------------------------------------- commands
def _open(args) -> Jar:
    if args.jar:
        return Jar(args.jar)
    if not args.exe:
        raise JavaError("give --jar, or --exe to look beside the game")
    jars = find_jars(os.path.dirname(os.path.abspath(args.exe)))
    if not jars:
        raise JavaError("no archive with Java classes beside %s" % os.path.basename(args.exe))
    return Jar(jars[0])


def _line(m: Member) -> str:
    return "    %s%-28s %s" % ("static " if m.static else "", m.name, m.desc)


def cmd_info(args) -> int:
    with _open(args) as jar:
        own = jar.own()
        print("jar           %s" % jar.path)
        print("starts with   %s" % (jar.manifest() or "-"))
        print("classes       %d, %d of them the game's own" % (len(jar.names), len(own)))
        share = hidden_share(own)
        print("hidden names  %d%%" % round(100 * share))
        packages: dict[str, int] = {}
        for n in own:
            packages[n.rpartition("/")[0]] = packages.get(n.rpartition("/")[0], 0) + 1
        for p, n in sorted(packages.items(), key=lambda x: -x[1])[:args.limit]:
            print("%6d  %s" % (n, p))
        if share > 0.2:
            print("Hidden names change with every build: let the helper look for what a class does (its texts, the members that kept their names).")
    return 0


def cmd_find(args) -> int:
    words = [w.lower() for w in args.words]
    n = 0
    with _open(args) as jar:
        for name in jar.own(args.all):
            c = jar.read(name)
            hits = ["class"] if any(w in name.lower() for w in words) else []
            hits += ["%s %s" % (m.name, m.desc) for m in c.fields + c.methods if any(w in m.name.lower() for w in words)]
            hits += ["text %r" % t[:80] for t in dict.fromkeys(c.texts()) if any(w in t.lower() for w in words)]
            for h in hits:
                n += 1
                if n <= args.limit:
                    print("%s  %s" % (name, h))
    print("%d found%s" % (n, ", %d shown" % args.limit if n > args.limit else ""))
    return 0 if n else 1


def cmd_show(args) -> int:
    with _open(args) as jar:
        c = jar.read(jar.resolve(args.cls))
        print("%s : %s%s" % (c.name, c.base, "  (" + ", ".join(c.interfaces) + ")" if c.interfaces else ""))
        for m in c.fields:
            print(_line(m))
        for m in c.methods:
            print(_line(m))
            if args.code:
                for u in uses(c, m):
                    print("        %s" % u)
    return 0


def cmd_uses(args) -> int:
    owner, dot, member = args.member.rpartition(".")
    if not dot:
        raise JavaError("give CLASS.MEMBER")
    n = 0
    with _open(args) as jar:
        owner = jar.resolve(owner)
        for name in jar.own(args.all):
            c = jar.read(name)
            for m in c.methods:
                for op in dict.fromkeys(u.op for u in uses(c, m) if u.owner == owner and u.name == member):
                    print("%-4s %s.%s %s" % (op, name, m.name, m.desc))
                    n += 1
    print("%d found" % n)
    return 0 if n else 1


def cmd_compare(args) -> int:
    with _open(args) as a, Jar(args.other) as b:
        old = a.read(a.resolve(args.cls))
        new = b.read(b.resolve(args.cls))
        moved = compare(old, new)
        for m, now in moved:
            print("%s %s -> %s" % (m.name, m.desc, "%s %s" % (now.name, now.desc) if now else "?"))
        print("%d of %d members have another name" % (len(moved), len(old.fields) + len(old.methods)))
    return 0


def register_commands(sub) -> None:
    p = sub.add_parser("java", help="classes of a Java game: find, show and follow them (no signatures there)")
    ss = p.add_subparsers(dest="java_command", metavar="<command>")
    ss.required = True

    def common(sp) -> None:
        sp.add_argument("--jar", metavar="PATH", help="the game's jar")
        sp.add_argument("--exe", metavar="PATH", help="the game's exe: the largest jar beside it is used")
        sp.add_argument("--limit", type=int, default=200, help="lines at most (default 200)")
        sp.add_argument("--all", action="store_true", help="also the libraries the game brings along")

    sp = ss.add_parser("info", help="the game's jar, its packages and how many names are hidden")
    common(sp)
    sp.set_defaults(func=cmd_info)
    sp = ss.add_parser("find", help="classes, members and texts with a word in them")
    common(sp)
    sp.add_argument("words", nargs="+")
    sp.set_defaults(func=cmd_find)
    sp = ss.add_parser("show", help="one class")
    common(sp)
    sp.add_argument("cls", metavar="CLASS")
    sp.add_argument("--code", action="store_true", help="also what each method touches")
    sp.set_defaults(func=cmd_show)
    sp = ss.add_parser("uses", help="where a field or method is used")
    common(sp)
    sp.add_argument("member", metavar="CLASS.MEMBER")
    sp.set_defaults(func=cmd_uses)
    sp = ss.add_parser("compare", help="members of a class that have another name in another build")
    common(sp)
    sp.add_argument("--with", dest="other", metavar="PATH", required=True, help="the jar of the other build")
    sp.add_argument("cls", metavar="CLASS")
    sp.set_defaults(func=cmd_compare)


__all__ = ["ClassInfo", "Jar", "JavaError", "Member", "Use", "compare", "find_jars", "hidden_share", "read_class", "uses"]
