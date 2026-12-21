// Keeps the helper buildable without the game.
//
//   stubgen write <helper.dll> <game folder> <stubs folder>   writes declarations (no code) of only
//                                                             those game members the helper uses
//   stubgen check <helper.dll> <game folder>                  proves that every game member the helper
//                                                             uses is in the installed game
//   stubgen ids <helper.dll> <stubs or game folder> <trainer.json>
//                                                             proves that the cheat file and the helper
//                                                             name the same values, of the same kinds
//
// Run "write" on a helper built against the installed game, and "check" on the one built against the stubs.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;
using System.Text;

string[] gameAssemblies = { "Assembly-CSharp", "Definition", "KeyValue.Runtime", "UnityEngine.CoreModule", "UnityEngine.UIModule" };

if (args.Length < 3 || args[0] != "write" && args[0] != "check" && args[0] != "ids" || args[0] != "check" && args.Length < 4)
{
    Console.Error.WriteLine("usage: stubgen write|check|ids <helper.dll> <game folder> [stubs folder | trainer.json]");
    return 2;
}
string game = args[2];
AssemblyLoadContext.Default.Resolving += (ctx, name) =>
{
    string p = Path.Combine(game, name.Name + ".dll");
    return File.Exists(p) ? ctx.LoadFromAssemblyPath(Path.GetFullPath(p)) : null;
};
Module helper = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.GetFullPath(args[1])).ManifestModule;

if (args[0] == "ids")
{
    Type host = helper.GetType("ParadoxRailroader.Host"), cheats = helper.GetType("ParadoxRailroader.Cheats");
    cheats.GetMethod("Register", BindingFlags.Static | BindingFlags.Public).Invoke(null, null);
    var inHelper = ((string)host.GetMethod("Ids").Invoke(null, null)).Split('\n', StringSplitOptions.RemoveEmptyEntries)
        .Select(l => l.Split(' ')).ToDictionary(l => l[2], l => (list: int.Parse(l[0]), kind: l[1]));
    var key = host.GetMethod("Key");
    using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(args[3]));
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
        string at = $"find([paradox_railroader.dll+0x28]+0x{0xC0 + 16 * e.list:X}, 8, 0, 0xFFFFFFFFFFFFFFFF, 0x{key.Invoke(null, new object[] { id }):X16})+8";
        if (v.GetProperty("address").GetString() != at) Wrong($"{id}: its address should be {at}");
    }
    foreach (string id in inHelper.Keys) if (!used.Contains(id)) Wrong("not in the cheat file: " + id);
    Console.WriteLine($"{used.Count} cheats, {inHelper.Count} values in the helper, {wrong} wrong");
    return wrong == 0 ? 0 : 1;
}

bool Game(Type t) => t != null && gameAssemblies.Contains(t.Assembly.GetName().Name);
int missing = 0, found = 0;

IEnumerable<T> Rows<T>(int table, Func<int, T> read) where T : class
{
    for (int i = 1; ; i++)
    {
        T r = null;
        try
        {
            r = read(table << 24 | i);
        }
        catch (ArgumentOutOfRangeException)
        {
            yield break;
        }
        catch (Exception e)
        {
            missing++;
            Console.Error.WriteLine($"not in the game: {table:X2}{i:X6} {e.Message}");
        }
        if (r != null) yield return r;
    }
}

var types = new HashSet<Type>();
var members = new Dictionary<Type, HashSet<MemberInfo>>();

void Need(Type t)
{
    if (t == null) return;
    if (t.HasElementType)
    {
        Need(t.GetElementType());
        return;
    }
    if (t.IsGenericParameter) return;
    if (t.IsGenericType && !t.IsGenericTypeDefinition)
    {
        foreach (Type a in t.GetGenericArguments()) Need(a);
        t = t.GetGenericTypeDefinition();
    }
    if (!Game(t) || !types.Add(t)) return;
    members.TryAdd(t, new HashSet<MemberInfo>());
    Need(t.DeclaringType);
    Need(t.BaseType);
    if (t.IsGenericTypeDefinition)
        foreach (Type p in t.GetGenericArguments())
            foreach (Type c in p.GetGenericParameterConstraints()) Need(c);
}

void Use(MemberInfo m)
{
    Type t = m.DeclaringType;
    if (t == null) return;
    if (t.IsGenericType && !t.IsGenericTypeDefinition)
    {
        Need(t);
        t = t.GetGenericTypeDefinition();
        m = t.GetMembers((BindingFlags)62).FirstOrDefault(x => x.MetadataToken == m.MetadataToken) ?? m;
    }
    Need(t);
    if (!Game(t)) return;
    found++;
    if (m is MethodInfo g && g.IsGenericMethod && !g.IsGenericMethodDefinition) m = g.GetGenericMethodDefinition();
    if (!members[t].Add(m)) return;
    if (m is FieldInfo f) Need(f.FieldType);
    if (m is MethodBase b)
    {
        foreach (ParameterInfo p in b.GetParameters()) Need(p.ParameterType);
        if (b is MethodInfo mi)
        {
            Need(mi.ReturnType);
            if (mi.IsGenericMethodDefinition)
                foreach (Type p in mi.GetGenericArguments())
                    foreach (Type c in p.GetGenericParameterConstraints()) Need(c);
            string pair = mi.Name == "op_Equality" ? "op_Inequality" : mi.Name == "op_Inequality" ? "op_Equality" : null;
            if (pair != null) members[t].Add(t.GetMethod(pair, mi.GetParameters().Select(p => p.ParameterType).ToArray()));
        }
    }
}

foreach (Type t in Rows(0x01, k => helper.ResolveType(k))) Need(t);
// Inside the helper's own generic methods a type is open; any item stands in for it.
Type[] stand = Enumerable.Repeat(AssemblyLoadContext.Default.LoadFromAssemblyName(new AssemblyName("Assembly-CSharp")).GetType("TrainController"), 4).ToArray();
foreach (MemberInfo m in Rows(0x0A, k => helper.ResolveMember(k, stand, stand))) Use(m);
foreach (Type t in helper.GetTypes())
    foreach (MethodInfo m in t.GetMethods((BindingFlags)62))
        if (m.DeclaringType == t && m.GetBaseDefinition() is MethodInfo b && b != m) Use(b);

if (args[0] == "check")
{
    // Compiling every method makes the runtime look each member up for real, access and all.
    foreach (Type t in helper.GetTypes())
        foreach (MethodBase m in t.GetMembers((BindingFlags)62).OfType<MethodBase>())
        {
            if (m.DeclaringType != t || m.IsAbstract || m.ContainsGenericParameters || typeof(Delegate).IsAssignableFrom(t)) continue;
            try
            {
                RuntimeHelpers.PrepareMethod(m.MethodHandle);
            }
            catch (Exception e)
            {
                missing++;
                Console.Error.WriteLine($"{t.Name}.{m.Name}: {e.Message}");
            }
        }
    if (!(bool)helper.GetType("ParadoxRailroader.Hidden").GetProperty("AllFound").GetValue(null))
    {
        missing++;
        Console.Error.WriteLine("a private field is gone");
    }
    Console.WriteLine($"{found} game members used, {missing} missing");
    return missing == 0 ? 0 : 1;
}

// Extension methods are found through their class, and interfaces count once something needs them.
foreach (string a in gameAssemblies)
{
    var sb = new StringBuilder("// Written by stubgen: only names and shapes, for compiling. The game has the real thing.\n#pragma warning disable\n");
    foreach (var ns in types.Where(t => t.Assembly.GetName().Name == a && t.DeclaringType == null).GroupBy(t => t.Namespace ?? "").OrderBy(g => g.Key, StringComparer.Ordinal))
    {
        if (ns.Key != "") sb.Append("namespace ").Append(ns.Key).Append("\n{\n");
        foreach (Type t in ns.OrderBy(t => t.Name, StringComparer.Ordinal)) Emit(sb, t, ns.Key != "" ? "    " : "");
        if (ns.Key != "") sb.Append("}\n");
    }
    Directory.CreateDirectory(Path.Combine(args[3], a));
    File.WriteAllText(Path.Combine(args[3], a, "Stubs.cs"), sb.ToString());
}
Console.WriteLine($"{types.Count} types, {members.Values.Sum(m => m.Count)} members");
return missing == 0 ? 0 : 1;

string Esc(string n) => "@" + n;

string Name(Type t)
{
    if (t.IsByRef) return Name(t.GetElementType());
    if (t.IsArray) return Name(t.GetElementType()) + "[" + new string(',', t.GetArrayRank() - 1) + "]";
    if (t.IsPointer) return Name(t.GetElementType()) + "*";
    if (t.IsGenericParameter) return t.Name;
    if (t == typeof(void)) return "void";
    if (Nullable.GetUnderlyingType(t) is Type u) return Name(u) + "?";
    Type[] all = t.GetGenericArguments();
    int used = t.DeclaringType != null && !t.IsGenericParameter ? t.DeclaringType.GetGenericArguments().Length : 0;
    string head = t.DeclaringType != null
        ? Name(used > 0 ? t.DeclaringType.MakeGenericType(all.Take(used).ToArray()) : t.DeclaringType) + "."
        : "global::" + (string.IsNullOrEmpty(t.Namespace) ? "" : t.Namespace + ".");
    string own = t.Name.Split('`')[0];
    return head + own + (all.Length > used ? "<" + string.Join(", ", all.Skip(used).Select(Name)) + ">" : "");
}

string Constraints(Type[] ps)
{
    var sb = new StringBuilder();
    foreach (Type p in ps)
    {
        var c = new List<string>();
        var a = p.GenericParameterAttributes;
        if ((a & GenericParameterAttributes.NotNullableValueTypeConstraint) != 0) c.Add("struct");
        else
        {
            if ((a & GenericParameterAttributes.ReferenceTypeConstraint) != 0) c.Add("class");
            c.AddRange(p.GetGenericParameterConstraints().Select(Name));
            if ((a & GenericParameterAttributes.DefaultConstructorConstraint) != 0) c.Add("new()");
        }
        if (c.Count > 0) sb.Append(" where ").Append(p.Name).Append(" : ").Append(string.Join(", ", c));
    }
    return sb.ToString();
}

string Default(ParameterInfo p)
{
    if (!p.HasDefaultValue) return "";
    object v = p.DefaultValue;
    Type t = Nullable.GetUnderlyingType(p.ParameterType) ?? p.ParameterType;
    if (v == null) return " = default";
    if (t.IsEnum) return " = (" + Name(t) + ")(" + Convert.ToInt64(v) + ")";
    string s = v switch
    {
        bool b => b ? "true" : "false",
        string x => "\"" + x.Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"",
        float f => f.ToString("R", System.Globalization.CultureInfo.InvariantCulture) + "f",
        double d => d.ToString("R", System.Globalization.CultureInfo.InvariantCulture) + "d",
        char c => "(char)" + (int)c,
        _ => Convert.ToString(v, System.Globalization.CultureInfo.InvariantCulture),
    };
    return " = " + s;
}

string Parameters(MethodBase m, int skipLast = 0)
{
    var ps = m.GetParameters();
    bool ext = m.IsDefined(typeof(ExtensionAttribute), false);
    return string.Join(", ", ps.Take(ps.Length - skipLast).Select((p, i) =>
        (i == 0 && ext ? "this " : "") + (p.IsDefined(typeof(ParamArrayAttribute), false) ? "params " : "")
        + (p.ParameterType.IsByRef ? p.IsOut ? "out " : p.IsIn ? "in " : "ref " : "") + Name(p.ParameterType) + " " + Esc(p.Name ?? "a" + i) + Default(p)));
}

void Emit(StringBuilder sb, Type t, string pad)
{
    string own = t.Name.Split('`')[0];
    if (t.IsEnum)
    {
        sb.Append(pad).Append("public enum ").Append(own).Append(" : ").Append(Name(Enum.GetUnderlyingType(t)).Replace("global::System.", "") switch
        {
            "Byte" => "byte", "SByte" => "sbyte", "Int16" => "short", "UInt16" => "ushort", "UInt32" => "uint", "Int64" => "long", "UInt64" => "ulong", _ => "int",
        }).Append(" { ").Append(string.Join(", ", t.GetFields(BindingFlags.Static | BindingFlags.Public).Select(f => Esc(f.Name) + " = " + Convert.ToString(f.GetRawConstantValue())))).Append(" }\n");
        return;
    }
    Type[] gen = t.GetGenericArguments().Skip(t.DeclaringType?.GetGenericArguments().Length ?? 0).ToArray();
    string generic = gen.Length > 0 ? "<" + string.Join(", ", gen.Select(g => g.Name)) + ">" : "";
    if (typeof(Delegate).IsAssignableFrom(t))
    {
        MethodInfo inv = t.GetMethod("Invoke");
        sb.Append(pad).Append("public delegate ").Append(Name(inv.ReturnType)).Append(' ').Append(own).Append(generic).Append('(').Append(Parameters(inv)).Append(')').Append(Constraints(gen)).Append(";\n");
        return;
    }
    bool isStatic = t.IsAbstract && t.IsSealed;
    var bases = new List<string>();
    if (!t.IsValueType && !t.IsInterface && t.BaseType != null && t.BaseType != typeof(object)) bases.Add(Name(t.BaseType));
    foreach (Type i in t.GetInterfaces())
    {
        Type d = i.IsGenericType ? i.GetGenericTypeDefinition() : i;
        if (Game(d) && types.Contains(d)) bases.Add(Name(i));
    }
    sb.Append(pad).Append("public ").Append(isStatic ? "static " : t.IsAbstract && !t.IsInterface ? "abstract " : "")
        .Append(t.IsInterface ? "interface " : t.IsValueType ? "struct " : "class ").Append(own).Append(generic)
        .Append(bases.Count > 0 ? " : " + string.Join(", ", bases) : "").Append(Constraints(gen)).Append('\n').Append(pad).Append("{\n");
    string inner = pad + "    ";
    var used = members[t].Where(m => m != null).OrderBy(m => m.Name, StringComparer.Ordinal).ThenBy(m => m.MetadataToken).ToList();
    foreach (FieldInfo f in used.OfType<FieldInfo>())
    {
        if (f.IsLiteral) sb.Append(inner).Append("public const ").Append(Name(f.FieldType)).Append(' ').Append(Esc(f.Name)).Append(" = ").Append(f.GetRawConstantValue()).Append(";\n");
        else sb.Append(inner).Append("public ").Append(f.IsStatic ? "static " : "").Append(Name(f.FieldType)).Append(' ').Append(Esc(f.Name)).Append(";\n");
    }
    var ctors = used.OfType<ConstructorInfo>().ToList();
    if (!isStatic && !t.IsInterface && !t.IsValueType && !ctors.Any(c => c.GetParameters().Length == 0)) sb.Append(inner).Append("public ").Append(own).Append("() { }\n");
    foreach (ConstructorInfo c in ctors) sb.Append(inner).Append("public ").Append(own).Append('(').Append(Parameters(c)).Append(") => throw null;\n");
    var methods = used.OfType<MethodInfo>().ToList();
    var done = new HashSet<MethodInfo>();
    foreach (PropertyInfo p in t.GetProperties((BindingFlags)62))
    {
        bool get = methods.Contains(p.GetMethod), set = methods.Contains(p.SetMethod);
        if (!get && !set) continue;
        MethodInfo any = p.GetMethod ?? p.SetMethod;
        done.Add(p.GetMethod);
        done.Add(p.SetMethod);
        bool index = p.GetIndexParameters().Length > 0;
        sb.Append(inner).Append("public ").Append(Modifier(any, t)).Append(any.ReturnType.IsByRef ? "ref " : "").Append(Name(p.PropertyType)).Append(' ')
            .Append(index ? "this[" + Parameters(p.GetMethod ?? p.SetMethod, p.GetMethod == null ? 1 : 0) + "]" : Esc(p.Name))
            .Append(" { ").Append(get ? "get => throw null; " : "").Append(set ? "set { } " : "").Append("}\n");
    }
    foreach (EventInfo e in t.GetEvents((BindingFlags)62))
    {
        if (!methods.Contains(e.AddMethod) && !methods.Contains(e.RemoveMethod)) continue;
        done.Add(e.AddMethod);
        done.Add(e.RemoveMethod);
        sb.Append(inner).Append("public ").Append(Modifier(e.AddMethod, t)).Append("event ").Append(Name(e.EventHandlerType)).Append(' ').Append(Esc(e.Name)).Append(" { add { } remove { } }\n");
    }
    foreach (MethodInfo m in methods)
    {
        if (done.Contains(m)) continue;
        string ret = (m.ReturnType.IsByRef ? "ref " : "") + Name(m.ReturnType);
        if (m.Name is "op_Implicit" or "op_Explicit")
        {
            sb.Append(inner).Append("public static ").Append(m.Name == "op_Implicit" ? "implicit" : "explicit").Append(" operator ").Append(ret).Append('(').Append(Parameters(m)).Append(") => throw null;\n");
            continue;
        }
        string op = m.Name switch { "op_Equality" => "==", "op_Inequality" => "!=", "op_Addition" => "+", "op_Subtraction" => "-", "op_Multiply" => "*", "op_Division" => "/", _ => null };
        Type[] mg = m.IsGenericMethodDefinition ? m.GetGenericArguments() : Type.EmptyTypes;
        sb.Append(inner).Append("public ").Append(Modifier(m, t)).Append(ret).Append(' ').Append(op != null ? "operator " + op : Esc(m.Name))
            .Append(mg.Length > 0 ? "<" + string.Join(", ", mg.Select(g => g.Name)) + ">" : "").Append('(').Append(Parameters(m)).Append(')').Append(Constraints(mg)).Append(" => throw null;\n");
    }
    foreach (Type n in types.Where(x => x.DeclaringType == t).OrderBy(x => x.Name, StringComparer.Ordinal)) Emit(sb, n, inner);
    sb.Append(pad).Append("}\n");
}

string Modifier(MethodInfo m, Type t)
{
    if (m.IsStatic) return "static ";
    if (t.IsInterface || t.IsValueType || !m.IsVirtual || m.IsFinal) return "";
    // Overrides keep their slot, or the helper would call a method the game does not have.
    if (m.GetBaseDefinition() != m && members.TryGetValue(m.GetBaseDefinition().DeclaringType, out var b) && b.Contains(m.GetBaseDefinition())) return "override ";
    return "virtual ";
}
