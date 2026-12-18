// Keeps the helper buildable without the game.
//
//   stubgen write <helper.dll> <Terraria.exe> <stubs folder>   writes declarations (no code) of only those
//                                                             game members the helper uses
//   stubgen check <stub-built helper.dll> <game-built helper.dll>
//                                                             proves that the helper built against the
//                                                             stubs uses the game exactly as the one built
//                                                             against the installed game does
//   stubgen ids <helper.dll> <folder> <trainer.json>          proves that the cheat file and the helper
//                                                             name the same values, of the same kinds
//
// Terraria's graphics library (XNA) is partly native 32-bit code, which a 64-bit tool cannot load, so the
// game is read here as metadata (System.Reflection.Metadata) and never loaded. The helper reaches every
// member whose type comes from XNA by name (Hidden.cs); "write" refuses any other.
using System.Collections.Immutable;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;
using System.Runtime.Loader;
using System.Text;

const string GameAssembly = "Terraria";

if (args.Length < 3 || args[0] != "write" && args[0] != "check" && args[0] != "ids" || args[0] != "check" && args.Length < 4)
{
    Console.Error.WriteLine("usage: stubgen write|check|ids <helper.dll> <Terraria.exe | helper.dll | folder> [stubs folder | trainer.json]");
    return 2;
}

if (args[0] == "ids") return Ids(args[1], args[2], args[3]);
if (args[0] == "check")
{
    var stub = Uses(args[1]);
    var real = Uses(args[2]);
    int wrong = 0;
    foreach (string u in real.Except(stub)) { wrong++; Console.Error.WriteLine("the stubs lack, or have differently: " + u); }
    foreach (string u in stub.Except(real)) { wrong++; Console.Error.WriteLine("not in the game: " + u); }
    Console.WriteLine($"{real.Count} game members used, {wrong} different");
    return wrong == 0 ? 0 : 1;
}
return Write(args[1], args[2], args[3]);

// ---------------------------------------------------------------- check
// Every type and member of the game a helper refers to, written out with its signature.
static HashSet<string> Uses(string path)
{
    using var pe = new PEReader(File.OpenRead(path));
    MetadataReader md = pe.GetMetadataReader();
    var names = new Names(md);
    var all = new HashSet<string>();
    foreach (TypeReferenceHandle h in md.TypeReferences)
        if (names.Scope(h) == GameAssembly) all.Add("type " + names.Of(h));
        else if (names.Scope(h).StartsWith("Microsoft.Xna", StringComparison.Ordinal)) throw new InvalidOperationException("the helper uses XNA: " + names.Of(h));
    foreach (MemberReferenceHandle h in md.MemberReferences)
    {
        MemberReference m = md.GetMemberReference(h);
        if (m.Parent.Kind != HandleKind.TypeReference || names.Scope((TypeReferenceHandle)m.Parent) != GameAssembly) continue;
        all.Add(names.Of((TypeReferenceHandle)m.Parent) + "::" + md.GetString(m.Name) + " " + names.Signature(m));
    }
    return all;
}

// ---------------------------------------------------------------- ids
static int Ids(string helperPath, string folder, string trainer)
{
    AssemblyLoadContext.Default.Resolving += (ctx, name) =>
    {
        string p = Path.Combine(folder, name.Name + ".dll");
        return File.Exists(p) ? ctx.LoadFromAssemblyPath(Path.GetFullPath(p)) : null;
    };
    Module helper = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.GetFullPath(helperPath)).ManifestModule;
    Type host = helper.GetType("ParadoxTerraria.Host"), cheats = helper.GetType("ParadoxTerraria.Cheats");
    cheats.GetMethod("Register", BindingFlags.Static | BindingFlags.Public).Invoke(null, null);
    var inHelper = ((string)host.GetMethod("Ids").Invoke(null, null)).Split('\n', StringSplitOptions.RemoveEmptyEntries)
        .Select(l => l.Split(' ')).ToDictionary(l => l[2], l => (list: int.Parse(l[0]), kind: l[1]));
    var key = host.GetMethod("Key");
    using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(trainer));
    var values = doc.RootElement.GetProperty("values");
    int wrong = 0;
    void Wrong(string what) { wrong++; Console.Error.WriteLine(what); }
    var used = new HashSet<string>();
    foreach (var c in doc.RootElement.GetProperty("cheats").EnumerateArray())
    {
        string id = c.GetProperty("value").GetString(), control = c.GetProperty("control").GetString();
        used.Add(id);
        if (!inHelper.TryGetValue(id, out var e))
        {
            Wrong("not in the helper: " + id);
            continue;
        }
        var v = values.GetProperty(id);
        string kind = control switch { "toggle" => "Flag", "button" => "Button", "select" => "Choice", _ => v.GetProperty("type").GetString() == "f32" ? "Float" : "Int" };
        if (kind != e.kind) Wrong($"{id}: {kind} in the cheat file, {e.kind} in the helper");
        string at = $"find([paradox_terraria.dll+0x28]+0x{0xC0 + 16 * e.list:X}, 8, 0, 0xFFFFFFFFFFFFFFFF, 0x{key.Invoke(null, new object[] { id }):X16})+8";
        if (v.GetProperty("address").GetString() != at) Wrong($"{id}: its address should be {at}");
    }
    foreach (string id in inHelper.Keys) if (!used.Contains(id)) Wrong("not in the cheat file: " + id);
    Console.WriteLine($"{used.Count} cheats, {inHelper.Count} values in the helper, {wrong} wrong");
    return wrong == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- write
static int Write(string helperPath, string gamePath, string stubsFolder)
{
    using var hpe = new PEReader(File.OpenRead(helperPath));
    using var gpe = new PEReader(File.OpenRead(gamePath));
    MetadataReader h = hpe.GetMetadataReader(), g = gpe.GetMetadataReader();
    var hn = new Names(h);
    var game = new Game(g);

    // What the helper refers to.
    var wanted = new SortedSet<string>(StringComparer.Ordinal);
    var members = new Dictionary<string, List<(string name, string sig, MemberReference m)>>();
    foreach (TypeReferenceHandle t in h.TypeReferences)
        if (hn.Scope(t) == GameAssembly) wanted.Add(hn.Of(t));
    foreach (MemberReferenceHandle mh in h.MemberReferences)
    {
        MemberReference m = h.GetMemberReference(mh);
        if (m.Parent.Kind != HandleKind.TypeReference || hn.Scope((TypeReferenceHandle)m.Parent) != GameAssembly) continue;
        string owner = hn.Of((TypeReferenceHandle)m.Parent);
        if (!members.TryGetValue(owner, out var list)) members[owner] = list = new();
        list.Add((h.GetString(m.Name), hn.Signature(m), m));
    }

    // Each member's definition in the game, and the game types its declaration needs.
    var decl = new Dictionary<string, List<string>>();
    int missing = 0;
    foreach (var (owner, list) in members)
    {
        TypeDefinitionHandle td = game.Find(owner);
        if (td.IsNil) { missing++; Console.Error.WriteLine("not in the game: type " + owner); continue; }
        var lines = decl[owner] = new List<string>();
        var props = new Dictionary<string, (string type, bool isStatic, bool get, bool set)>();
        var events = new Dictionary<string, (string type, bool isStatic)>();
        foreach (var (name, sig, _) in list)
        {
            if (!game.FindMember(td, name, sig, out MemberInfo found))
            {
                missing++;
                Console.Error.WriteLine($"not in the game: {owner}::{name} {sig}");
                continue;
            }
            foreach (string t in found.Types) game.Need(t, wanted);
            switch (found.Kind)
            {
                case "field":
                    lines.Add($"public {(found.IsStatic ? "static " : "")}{found.Type} {Id(name)};");
                    break;
                case "get":
                case "set":
                {
                    string p = name.Substring(4);
                    props.TryGetValue(p, out var cur);
                    string type = found.Kind == "get" ? found.Type : found.ParameterTypes[0];
                    props[p] = (type, found.IsStatic, cur.get || found.Kind == "get", cur.set || found.Kind == "set");
                    break;
                }
                case "add":
                case "remove":
                    events[name.Substring(name.IndexOf('_') + 1)] = (found.ParameterTypes[0], found.IsStatic);
                    break;
                case "ctor":
                    lines.Add($"public {Simple(owner)}({found.Parameters}) {{ }}");
                    break;
                default:
                    lines.Add($"public {(found.IsStatic ? "static " : "")}{found.Type} {Id(name)}{found.Generics}({found.Parameters}) => throw null;");
                    break;
            }
        }
        foreach (var (p, v) in props)
            lines.Add($"public {(v.isStatic ? "static " : "")}{v.type} {Id(p)} {{ {(v.get ? "get => throw null; " : "")}{(v.set ? "set { } " : "")}}}");
        foreach (var (e, v) in events)
            lines.Add($"public {(v.isStatic ? "static " : "")}event {v.type} {Id(e)} {{ add {{ }} remove {{ }} }}");
    }
    foreach (string t in wanted.ToList()) game.Need(t, wanted);
    if (missing > 0) return 1;

    // Types, nested in the types and namespaces they are in.
    var sb = new StringBuilder();
    sb.Append("// Written by stubgen from the members the helper uses (see ../../README.md). Not the game's code:\n");
    sb.Append("// names and shapes only, so the helper builds without the game.\n");
    sb.Append("#pragma warning disable CS0067, CS0626, CS0649, CS0169, CS0414, CS8618\n");
    var tops = wanted.Where(t => !t.Contains('/')).GroupBy(t => t.Contains('.') ? t.Substring(0, t.LastIndexOf('.')) : "");
    foreach (var ns in tops.OrderBy(x => x.Key, StringComparer.Ordinal))
    {
        string indent = ns.Key == "" ? "" : "    ";
        if (ns.Key != "") sb.Append("\nnamespace ").Append(ns.Key).Append("\n{\n");
        foreach (string t in ns) game.Declare(t, wanted, decl, sb, indent);
        if (ns.Key != "") sb.Append("}\n");
    }
    string dir = Path.Combine(stubsFolder, GameAssembly);
    Directory.CreateDirectory(dir);
    File.WriteAllText(Path.Combine(dir, "Stubs.cs"), sb.ToString());
    int count = members.Values.Sum(l => l.Count);
    Console.WriteLine($"{wanted.Count} types, {count} members");
    return 0;
}

static string Simple(string full)
{
    string last = full.Substring(full.LastIndexOf('/') + 1);
    last = last.Substring(last.LastIndexOf('.') + 1);
    int tick = last.IndexOf('`');
    return tick < 0 ? last : last.Substring(0, tick);
}

static string Id(string name) => name is "base" or "object" or "string" or "event" or "params" or "lock" or "fixed" ? "@" + name : name;

// ---------------------------------------------------------------- names
// Full names: "Namespace.Type", nested types as "Namespace.Outer/Inner", generic ones with their `N.
sealed class Names : ISignatureTypeProvider<string, object>
{
    private readonly MetadataReader md;
    public Names(MetadataReader md) => this.md = md;

    public string Scope(TypeReferenceHandle h)
    {
        TypeReference t = md.GetTypeReference(h);
        return t.ResolutionScope.Kind switch
        {
            HandleKind.AssemblyReference => md.GetString(md.GetAssemblyReference((AssemblyReferenceHandle)t.ResolutionScope).Name),
            HandleKind.TypeReference => Scope((TypeReferenceHandle)t.ResolutionScope),
            _ => "",
        };
    }

    public string Of(TypeReferenceHandle h)
    {
        TypeReference t = md.GetTypeReference(h);
        if (t.ResolutionScope.Kind == HandleKind.TypeReference) return Of((TypeReferenceHandle)t.ResolutionScope) + "/" + md.GetString(t.Name);
        string ns = md.GetString(t.Namespace);
        return (ns.Length > 0 ? ns + "." : "") + md.GetString(t.Name);
    }

    public string Signature(MemberReference m) => m.GetKind() == MemberReferenceKind.Field
        ? m.DecodeFieldSignature(this, null)
        : Method(m.DecodeMethodSignature(this, null));

    public static string Method(MethodSignature<string> s) =>
        (s.Header.IsInstance ? "instance " : "static ") + s.ReturnType + (s.GenericParameterCount > 0 ? "<" + s.GenericParameterCount + ">" : "") +
        "(" + string.Join(",", s.ParameterTypes) + ")";

    public string GetTypeFromReference(MetadataReader r, TypeReferenceHandle h, byte kind) => Of(h);
    public string GetTypeFromDefinition(MetadataReader r, TypeDefinitionHandle h, byte kind) => Game.FullName(r, h);
    public string GetTypeFromSpecification(MetadataReader r, object c, TypeSpecificationHandle h, byte kind) => r.GetTypeSpecification(h).DecodeSignature(this, c);
    public string GetPrimitiveType(PrimitiveTypeCode c) => "System." + c switch
    {
        PrimitiveTypeCode.Boolean => "Boolean", PrimitiveTypeCode.Char => "Char", PrimitiveTypeCode.SByte => "SByte", PrimitiveTypeCode.Byte => "Byte",
        PrimitiveTypeCode.Int16 => "Int16", PrimitiveTypeCode.UInt16 => "UInt16", PrimitiveTypeCode.Int32 => "Int32", PrimitiveTypeCode.UInt32 => "UInt32",
        PrimitiveTypeCode.Int64 => "Int64", PrimitiveTypeCode.UInt64 => "UInt64", PrimitiveTypeCode.Single => "Single", PrimitiveTypeCode.Double => "Double",
        PrimitiveTypeCode.String => "String", PrimitiveTypeCode.Object => "Object", PrimitiveTypeCode.Void => "Void", PrimitiveTypeCode.IntPtr => "IntPtr",
        PrimitiveTypeCode.UIntPtr => "UIntPtr", PrimitiveTypeCode.TypedReference => "TypedReference", _ => c.ToString(),
    };
    public string GetSZArrayType(string e) => e + "[]";
    public string GetArrayType(string e, ArrayShape s) => e + "[" + new string(',', s.Rank - 1) + "]";
    public string GetByReferenceType(string e) => e + "&";
    public string GetPointerType(string e) => e + "*";
    public string GetPinnedType(string e) => e;
    public string GetModifiedType(string m, string u, bool required) => u;
    public string GetGenericInstantiation(string g, ImmutableArray<string> a) => g + "<" + string.Join(",", a) + ">";
    public string GetGenericTypeParameter(object c, int i) => "!" + i;
    public string GetGenericMethodParameter(object c, int i) => "!!" + i;
    public string GetFunctionPointerType(MethodSignature<string> s) => "method " + Method(s);
}

sealed class MemberInfo
{
    public string Kind = "", Type = "", Parameters = "", Generics = "";
    public bool IsStatic;
    public List<string> ParameterTypes = new();
    public List<string> Types = new();   // game types the declaration names
}

// The game's metadata: its types, their members, and C# declarations of the ones the helper uses.
sealed class Game
{
    private readonly MetadataReader md;
    private readonly Names names;
    private readonly Dictionary<string, TypeDefinitionHandle> byName = new(StringComparer.Ordinal);

    public Game(MetadataReader md)
    {
        this.md = md;
        names = new Names(md);
        foreach (TypeDefinitionHandle h in md.TypeDefinitions) byName[FullName(md, h)] = h;
    }

    public static string FullName(MetadataReader md, TypeDefinitionHandle h)
    {
        TypeDefinition t = md.GetTypeDefinition(h);
        TypeDefinitionHandle outer = t.GetDeclaringType();
        if (!outer.IsNil) return FullName(md, outer) + "/" + md.GetString(t.Name);
        string ns = md.GetString(t.Namespace);
        return (ns.Length > 0 ? ns + "." : "") + md.GetString(t.Name);
    }

    public TypeDefinitionHandle Find(string full) => byName.TryGetValue(full, out var h) ? h : default;

    private bool IsGame(string t) => byName.ContainsKey(Strip(t));

    // "Ns.A/B<System.Int32>[]&" without its array, reference and generic arguments.
    private static string Strip(string t)
    {
        int lt = t.IndexOf('<');
        if (lt >= 0) t = t.Substring(0, lt);
        return t.TrimEnd('[', ']', ',', '&', '*');
    }

    private string Base(TypeDefinition t) => t.BaseType.IsNil ? "" : t.BaseType.Kind switch
    {
        HandleKind.TypeDefinition => FullName(md, (TypeDefinitionHandle)t.BaseType),
        HandleKind.TypeReference => names.Of((TypeReferenceHandle)t.BaseType),
        _ => md.GetTypeSpecification((TypeSpecificationHandle)t.BaseType).DecodeSignature(names, null),
    };

    // A game type, the types it is nested in and its game base types.
    public void Need(string type, SortedSet<string> wanted)
    {
        foreach (string part in Parts(type))
        {
            string t = Strip(part);
            if (!byName.TryGetValue(t, out var h)) continue;
            if (wanted.Add(t) || true)
            {
                int slash = t.LastIndexOf('/');
                if (slash > 0) wanted.Add(t.Substring(0, slash));
                string b = Base(md.GetTypeDefinition(h));
                if (IsGame(b) && !wanted.Contains(Strip(b))) Need(b, wanted);
            }
        }
    }

    // A type and the type arguments inside it.
    private static IEnumerable<string> Parts(string t) => t.Split(new[] { '<', '>', ',' }, StringSplitOptions.RemoveEmptyEntries).Select(s => s.Trim());

    public bool FindMember(TypeDefinitionHandle owner, string name, string sig, out MemberInfo info)
    {
        info = null;
        for (TypeDefinitionHandle at = owner; !at.IsNil;)
        {
            TypeDefinition t = md.GetTypeDefinition(at);
            if (sig.StartsWith("instance ") || sig.StartsWith("static "))
            {
                foreach (MethodDefinitionHandle mh in t.GetMethods())
                {
                    MethodDefinition m = md.GetMethodDefinition(mh);
                    if (md.GetString(m.Name) != name) continue;
                    MethodSignature<string> s = m.DecodeSignature(names, null);
                    if (Names.Method(s) != sig) continue;
                    info = Describe(m, s, name);
                    return true;
                }
            }
            else
            {
                foreach (FieldDefinitionHandle fh in t.GetFields())
                {
                    FieldDefinition f = md.GetFieldDefinition(fh);
                    if (md.GetString(f.Name) != name || f.DecodeSignature(names, null) != sig) continue;
                    info = new MemberInfo { Kind = "field", IsStatic = (f.Attributes & FieldAttributes.Static) != 0, Type = CSharp(sig) };
                    info.Types.Add(sig);
                    return true;
                }
            }
            string b = Base(t);
            at = byName.TryGetValue(b, out var bh) ? bh : default;
        }
        return false;
    }

    private MemberInfo Describe(MethodDefinition m, MethodSignature<string> s, string name)
    {
        var info = new MemberInfo { IsStatic = !s.Header.IsInstance, Type = CSharp(s.ReturnType) };
        info.Types.Add(s.ReturnType);
        bool special = (m.Attributes & MethodAttributes.SpecialName) != 0;
        info.Kind = name == ".ctor" ? "ctor" : special && name.StartsWith("get_") ? "get" : special && name.StartsWith("set_") ? "set"
            : special && name.StartsWith("add_") ? "add" : special && name.StartsWith("remove_") ? "remove" : "method";
        var generics = m.GetGenericParameters().Select(p => md.GetString(md.GetGenericParameter(p).Name)).ToList();
        if (generics.Count > 0) info.Generics = "<" + string.Join(", ", generics) + ">";
        var pnames = new Dictionary<int, Parameter>();
        foreach (ParameterHandle ph in m.GetParameters())
        {
            Parameter p = md.GetParameter(ph);
            pnames[p.SequenceNumber] = p;
        }
        var ps = new List<string>();
        for (int i = 0; i < s.ParameterTypes.Length; i++)
        {
            string pt = s.ParameterTypes[i];
            info.Types.Add(pt);
            info.ParameterTypes.Add(CSharp(pt, generics));
            pnames.TryGetValue(i + 1, out Parameter p);
            string pname = p.Name.IsNil ? "p" + i : md.GetString(p.Name);
            string mod = "";
            if (pt.EndsWith("&")) mod = (p.Attributes & ParameterAttributes.Out) != 0 && (p.Attributes & ParameterAttributes.In) == 0 ? "out " : "ref ";
            string d = "";
            if ((p.Attributes & ParameterAttributes.HasDefault) != 0) d = " = " + Default(p.GetDefaultValue(), pt);
            else if ((p.Attributes & ParameterAttributes.Optional) != 0) d = " = default";
            ps.Add(mod + CSharp(pt.TrimEnd('&'), generics) + " " + Id(pname) + d);
        }
        info.Parameters = string.Join(", ", ps);
        info.Type = CSharp(s.ReturnType, generics);
        return info;
    }

    private string Default(ConstantHandle c, string type)
    {
        if (c.IsNil) return "default";
        Constant k = md.GetConstant(c);
        BlobReader r = md.GetBlobReader(k.Value);
        string v = k.TypeCode switch
        {
            ConstantTypeCode.Boolean => r.ReadBoolean() ? "true" : "false",
            ConstantTypeCode.Char => "'\\u" + ((int)r.ReadChar()).ToString("x4") + "'",
            ConstantTypeCode.SByte => r.ReadSByte().ToString(),
            ConstantTypeCode.Byte => r.ReadByte().ToString(),
            ConstantTypeCode.Int16 => r.ReadInt16().ToString(),
            ConstantTypeCode.UInt16 => r.ReadUInt16().ToString(),
            ConstantTypeCode.Int32 => r.ReadInt32().ToString(),
            ConstantTypeCode.UInt32 => r.ReadUInt32() + "u",
            ConstantTypeCode.Int64 => r.ReadInt64() + "L",
            ConstantTypeCode.UInt64 => r.ReadUInt64() + "UL",
            ConstantTypeCode.Single => R(r.ReadSingle()) + "f",
            ConstantTypeCode.Double => R(r.ReadDouble()) + "d",
            ConstantTypeCode.String => "\"" + (r.ReadSerializedString() ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"",
            _ => "default",   // null: also right for a struct, whose default the game stores so
        };
        // An enum parameter's default is stored as its number.
        if (IsGame(type) && v != "default" && k.TypeCode != ConstantTypeCode.String && k.TypeCode != ConstantTypeCode.Boolean) v = "(" + CSharp(type) + ")" + v;
        return v;
    }

    private static string R(double d) => d.ToString("R", System.Globalization.CultureInfo.InvariantCulture)
        .Replace("∞", "1.0/0").Replace("NaN", "0.0/0");

    // C# for a type as Names writes it.
    public string CSharp(string t, List<string> generics = null)
    {
        if (t.StartsWith("!!")) return generics != null && int.TryParse(t.Substring(2), out int i) && i < generics.Count ? generics[i] : "T" + t.Substring(2);
        if (t.EndsWith("[]")) return CSharp(t.Substring(0, t.Length - 2), generics) + "[]";
        if (t.EndsWith("&")) return CSharp(t.Substring(0, t.Length - 1), generics);
        if (t.EndsWith("*")) return CSharp(t.Substring(0, t.Length - 1), generics) + "*";
        int lt = t.IndexOf('<');
        if (lt > 0)
        {
            string g = t.Substring(0, lt);
            var args = Split(t.Substring(lt + 1, t.Length - lt - 2)).Select(a => CSharp(a, generics));
            int tick = g.IndexOf('`');
            if (tick >= 0) g = g.Substring(0, tick);
            if (g == "System.Nullable") return args.First() + "?";
            return "global::" + g.Replace('/', '.') + "<" + string.Join(", ", args) + ">";
        }
        if (t == "System.Void") return "void";
        if (t.StartsWith("Microsoft.Xna")) throw new InvalidOperationException("an XNA type: reach this member through Hidden.cs (" + t + ")");
        return "global::" + t.Replace('/', '.');
    }

    private static IEnumerable<string> Split(string s)
    {
        int depth = 0, start = 0;
        for (int i = 0; i < s.Length; i++)
        {
            if (s[i] == '<') depth++;
            else if (s[i] == '>') depth--;
            else if (s[i] == ',' && depth == 0)
            {
                yield return s.Substring(start, i - start);
                start = i + 1;
            }
        }
        yield return s.Substring(start);
    }

    private static string Id(string name) => name is "base" or "object" or "string" or "event" or "params" or "lock" or "fixed" or "out" or "ref" or "in" ? "@" + name : name;

    public void Declare(string full, SortedSet<string> wanted, Dictionary<string, List<string>> decl, StringBuilder sb, string indent)
    {
        TypeDefinition t = md.GetTypeDefinition(byName[full]);
        string name = md.GetString(t.Name);
        int tick = name.IndexOf('`');
        var generics = t.GetGenericParameters().Select(p => md.GetString(md.GetGenericParameter(p).Name)).ToList();
        if (tick >= 0) name = name.Substring(0, tick) + "<" + string.Join(", ", generics) + ">";
        string b = Base(t);
        bool isInterface = (t.Attributes & TypeAttributes.Interface) != 0;
        string kind = isInterface ? "interface" : b == "System.Enum" ? "enum" : b == "System.ValueType" ? "struct" : b == "System.MulticastDelegate" ? "delegate" : "class";
        string mods = kind != "class" ? "" : (t.Attributes & TypeAttributes.Abstract) != 0 && (t.Attributes & TypeAttributes.Sealed) != 0 ? "static "
            : (t.Attributes & TypeAttributes.Abstract) != 0 ? "abstract " : "";
        if (kind == "delegate")
        {
            foreach (MethodDefinitionHandle mh in t.GetMethods())
            {
                MethodDefinition m = md.GetMethodDefinition(mh);
                if (md.GetString(m.Name) != "Invoke") continue;
                MemberInfo inv = Describe(m, m.DecodeSignature(names, null), "Invoke");
                sb.Append(indent).Append($"public delegate {inv.Type} {name}({inv.Parameters});\n");
            }
            return;
        }
        string under = "";
        if (kind == "enum")
            foreach (FieldDefinitionHandle fh in t.GetFields())
            {
                FieldDefinition f = md.GetFieldDefinition(fh);
                if ((f.Attributes & FieldAttributes.Static) == 0) under = " : " + CSharp(f.DecodeSignature(names, null));
            }
        string inherits = kind == "class" && IsGame(b) ? " : " + CSharp(b) : "";
        sb.Append(indent).Append($"public {mods}{kind} {name}{under}{inherits}\n").Append(indent).Append("{\n");
        if (kind == "enum")
            foreach (FieldDefinitionHandle fh in t.GetFields())
            {
                FieldDefinition f = md.GetFieldDefinition(fh);
                if ((f.Attributes & FieldAttributes.Static) == 0) continue;
                BlobReader r = md.GetBlobReader(md.GetConstant(f.GetDefaultValue()).Value);
                long v = md.GetConstant(f.GetDefaultValue()).TypeCode switch
                {
                    ConstantTypeCode.Byte => r.ReadByte(), ConstantTypeCode.SByte => r.ReadSByte(), ConstantTypeCode.Int16 => r.ReadInt16(),
                    ConstantTypeCode.UInt16 => r.ReadUInt16(), ConstantTypeCode.UInt32 => r.ReadUInt32(), ConstantTypeCode.Int64 => r.ReadInt64(), _ => r.ReadInt32(),
                };
                sb.Append(indent).Append("    ").Append(Id(md.GetString(f.Name))).Append(" = ").Append(v).Append(",\n");
            }
        if (decl.TryGetValue(full, out var lines))
            foreach (string l in lines.Distinct())
                sb.Append(indent).Append("    ").Append(mods == "static " ? l : l).Append('\n');
        foreach (string inner in wanted.Where(w => w.StartsWith(full + "/") && !w.Substring(full.Length + 1).Contains('/')))
            Declare(inner, wanted, decl, sb, indent + "    ");
        sb.Append(indent).Append("}\n");
    }
}
