// Proves that the Hacknet helper fits.
//
//   check game <helper.dll> <Hacknet.exe>    every member of the game the helper asks for by name is there,
//                                            with the type or the number of parameters it expects
//   check ids <helper.dll> <trainer.json>    the cheat file and the helper name the same values, of the
//                                            same kinds
//
// The game is only read as a file, never run.
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.Loader;

if (args.Length != 3 || args[0] != "game" && args[0] != "ids")
{
    Console.Error.WriteLine("usage: check game|ids <helper.dll> <Hacknet.exe | trainer.json>");
    return 2;
}
Module helper = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.GetFullPath(args[1])).ManifestModule;
int wrong = 0;
void Wrong(string what) { wrong++; Console.Error.WriteLine(what); }

if (args[0] == "game")
{
    using var pe = new PEReader(File.OpenRead(args[2]));
    MetadataReader md = pe.GetMetadataReader();
    var all = new HashSet<string>();
    foreach (TypeDefinitionHandle h in md.TypeDefinitions)
    {
        TypeDefinition t = md.GetTypeDefinition(h);
        if (md.GetString(t.Namespace) != "Hacknet") continue;
        string name = md.GetString(t.Name);
        foreach (FieldDefinitionHandle f in t.GetFields())
            all.Add($"{name} {md.GetString(md.GetFieldDefinition(f).Name)} {md.GetFieldDefinition(f).DecodeSignature(new Short(), null)}");
        foreach (MethodDefinitionHandle m in t.GetMethods())
            all.Add($"{name} {md.GetString(md.GetMethodDefinition(m).Name)} {md.GetMethodDefinition(m).DecodeSignature(new Short(), null).ParameterTypes.Length}");
    }
    string[] members = ((string)helper.GetType("ParadoxHacknet.Hidden").GetMethod("Members").Invoke(null, null)).Split('\n');
    foreach (string m in members) if (!all.Contains(m)) Wrong("not in the game: " + m);
    Console.WriteLine($"{members.Length} game members used, {wrong} missing");
    return wrong == 0 ? 0 : 1;
}

Type host = helper.GetType("ParadoxHacknet.Host"), cheats = helper.GetType("ParadoxHacknet.Cheats");
cheats.GetMethod("Register", BindingFlags.Static | BindingFlags.Public).Invoke(null, null);
var inHelper = ((string)host.GetMethod("Ids").Invoke(null, null)).Split('\n', StringSplitOptions.RemoveEmptyEntries)
    .Select(l => l.Split(' ')).ToDictionary(l => l[2], l => (list: int.Parse(l[0]), kind: l[1]));
var key = host.GetMethod("Key");
using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(args[2]));
var values = doc.RootElement.GetProperty("values");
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
    string at = $"find([paradox_hacknet.dll+0x28]+0x{0xC0 + 16 * e.list:X}, 8, 0, 0xFFFFFFFFFFFFFFFF, 0x{key.Invoke(null, new object[] { id }):X16})+8";
    if (v.GetProperty("address").GetString() != at) Wrong($"{id}: its address should be {at}");
}
foreach (string id in inHelper.Keys) if (!used.Contains(id)) Wrong("not in the cheat file: " + id);
Console.WriteLine($"{used.Count} cheats, {inHelper.Count} values in the helper, {wrong} wrong");
return wrong == 0 ? 0 : 1;

// Types by their short name only.
sealed class Short : ISignatureTypeProvider<string, object>
{
    public string GetPrimitiveType(PrimitiveTypeCode c) => c.ToString();
    public string GetTypeFromDefinition(MetadataReader r, TypeDefinitionHandle h, byte k) => r.GetString(r.GetTypeDefinition(h).Name);
    public string GetTypeFromReference(MetadataReader r, TypeReferenceHandle h, byte k) => r.GetString(r.GetTypeReference(h).Name);
    public string GetTypeFromSpecification(MetadataReader r, object c, TypeSpecificationHandle h, byte k) => r.GetTypeSpecification(h).DecodeSignature(this, c);
    public string GetGenericInstantiation(string t, System.Collections.Immutable.ImmutableArray<string> a) => t;
    public string GetSZArrayType(string t) => t + "[]";
    public string GetArrayType(string t, ArrayShape s) => t + "[,]";
    public string GetByReferenceType(string t) => t + "&";
    public string GetPointerType(string t) => t + "*";
    public string GetPinnedType(string t) => t;
    public string GetModifiedType(string m, string t, bool r) => t;
    public string GetFunctionPointerType(MethodSignature<string> s) => "function";
    public string GetGenericMethodParameter(object c, int i) => "!!" + i;
    public string GetGenericTypeParameter(object c, int i) => "!" + i;
}
