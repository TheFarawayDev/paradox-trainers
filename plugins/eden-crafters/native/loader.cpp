// The part of the Eden Crafters trainer that Paradox loads into the game. The game runs on Java, so this
// DLL only opens the door: it waits for the game's Java and its classes, puts the helper it carries
// inside (../java) next to them and starts it. The helper does everything else.
//
// The shared block (docs/platform/CHEAT_FILE.md, "In-game helpers") is found through the reserved
// bytes at 0x28 of this module's own header.
#include <windows.h>

#include <jni.h>
#include <jvmti.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

#pragma pack(push, 1)
struct Block {
    char magic[8] = {'P', 'D', 'X', 'P', 'L', 'U', 'G', '1'};
    volatile uint64_t alive = 0;    // written by Paradox ten times a second: GetTickCount64
    volatile uint32_t state = 0;    // 0 starting, 1 ready, 2 cannot work here, 3 off for now
    uint32_t reserved = 0;
    char text[168] = {};            // for 2 and 3: why, for the player
    struct {
        uint64_t data;
        uint32_t capacity, size;
    } lists[8] = {};                // of pointers to slots { u64 key, 4-byte value, ... }
};
#pragma pack(pop)
static_assert(offsetof(Block, lists) == 0xC0 && sizeof(Block) == 0x140);

// The block, then the helper's own lists and slots (Host.java counts the same way).
struct Region {
    Block block;
    uint8_t rest[6 * 512 * 8 + 600 * 32] = {};
};
alignas(64) Region g_region;
HMODULE g_self = nullptr;
jvmtiEnv* g_tools = nullptr;

constexpr char kUnsupported[] = "This version of the game is not supported yet.";

void fail(const char* why)
{
    strncpy_s(g_region.block.text, why, _TRUNCATE);
    g_region.block.state = 2;
}

// ---------------------------------------------------------------------- what the helper asks of us

jint JNICALL redefine(JNIEnv* env, jclass, jobjectArray classes, jobjectArray code)
{
    const jsize n = env->GetArrayLength(classes);
    std::vector<jvmtiClassDefinition> all(static_cast<size_t>(n));
    std::vector<jbyteArray> arrays(static_cast<size_t>(n));
    for (jsize i = 0; i < n; ++i) {
        arrays[i] = static_cast<jbyteArray>(env->GetObjectArrayElement(code, i));
        all[i].klass = static_cast<jclass>(env->GetObjectArrayElement(classes, i));
        all[i].class_byte_count = env->GetArrayLength(arrays[i]);
        all[i].class_bytes = reinterpret_cast<unsigned char*>(env->GetByteArrayElements(arrays[i], nullptr));
    }
    const jvmtiError e = n ? g_tools->RedefineClasses(n, all.data()) : JVMTI_ERROR_NONE;
    for (jsize i = 0; i < n; ++i)
        env->ReleaseByteArrayElements(arrays[i], const_cast<jbyte*>(reinterpret_cast<const jbyte*>(all[i].class_bytes)), JNI_ABORT);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return static_cast<jint>(e);
}

// Whether the game itself has begun to use a class: looking into it before would start it too early.
jboolean JNICALL ready(JNIEnv*, jclass, jclass c)
{
    jint status = 0;
    return g_tools->GetClassStatus(c, &status) == JVMTI_ERROR_NONE && (status & JVMTI_CLASS_STATUS_INITIALIZED) ? JNI_TRUE : JNI_FALSE;
}

jlong JNICALL clock64(JNIEnv*, jclass)
{
    return static_cast<jlong>(GetTickCount64());
}

// ------------------------------------------------------------------------------- into the game's Java

struct Part {
    std::string name;
    const uint8_t* data;
    uint32_t size;
};

// The helper's classes, packed by the jar tool without compression.
std::vector<Part> parts()
{
    std::vector<Part> out;
    const HRSRC res = FindResourceW(g_self, L"HELPER", RT_RCDATA);
    const HGLOBAL data = res ? LoadResource(g_self, res) : nullptr;
    const auto* p = data ? static_cast<const uint8_t*>(LockResource(data)) : nullptr;
    if (!p) return out;
    const uint8_t* end = p + SizeofResource(g_self, res);
    const auto u16 = [](const uint8_t* q) { return static_cast<uint32_t>(q[0] | q[1] << 8); };
    const auto u32 = [&](const uint8_t* q) { return u16(q) | u16(q + 2) << 16; };
    while (end - p >= 30 && u32(p) == 0x04034b50) {
        if (u16(p + 6) & 8 || u16(p + 8) != 0) return {};    // sizes unknown here, or compressed
        const uint32_t size = u32(p + 18), name = u16(p + 26), extra = u16(p + 28);
        const uint8_t* body = p + 30 + name + extra;
        if (body > end || size > static_cast<size_t>(end - body)) return {};
        std::string n(reinterpret_cast<const char*>(p + 30), name);
        if (n.size() > 6 && n.ends_with(".class")) out.push_back({n.substr(0, n.size() - 6), body, size});
        p = body + size;
    }
    return out;
}

using CreatedVmsFn = jint(JNICALL*)(JavaVM**, jsize, jsize*);

// A class of the game that is loaded by now, or null.
jclass gameClass(JNIEnv* env)
{
    jint n = 0;
    jclass* all = nullptr;
    jclass found = nullptr;
    if (g_tools->GetLoadedClasses(&n, &all) != JVMTI_ERROR_NONE) return nullptr;
    for (jint i = 0; i < n; ++i) {
        char* s = nullptr;
        if (!found && g_tools->GetClassSignature(all[i], &s, nullptr) == JVMTI_ERROR_NONE && s) {
            if (!strcmp(s, "Lnet/osaris/alchemist/descriptors/Container;")) found = static_cast<jclass>(env->NewLocalRef(all[i]));
            g_tools->Deallocate(reinterpret_cast<unsigned char*>(s));
        }
        env->DeleteLocalRef(all[i]);
    }
    g_tools->Deallocate(reinterpret_cast<unsigned char*>(all));
    return found;
}

bool startHelper(JNIEnv* env, jclass game, const std::vector<Part>& helper)
{
    jobject loader = nullptr;
    if (g_tools->GetClassLoader(game, &loader) != JVMTI_ERROR_NONE || !loader) return false;
    jclass host = nullptr;
    for (const Part& p : helper) {
        const jclass c = env->DefineClass(p.name.c_str(), loader, reinterpret_cast<const jbyte*>(p.data), static_cast<jsize>(p.size));
        if (!c) return false;
        if (p.name == "paradox/eden/Host") host = c;
        else env->DeleteLocalRef(c);
    }
    if (!host) return false;
    char n1[] = "redefine", s1[] = "([Ljava/lang/Class;[[B)I", n2[] = "ready", s2[] = "(Ljava/lang/Class;)Z", n3[] = "clock", s3[] = "()J";
    const JNINativeMethod natives[] = {
        {n1, s1, reinterpret_cast<void*>(&redefine)},
        {n2, s2, reinterpret_cast<void*>(&ready)},
        {n3, s3, reinterpret_cast<void*>(&clock64)},
    };
    if (env->RegisterNatives(host, natives, 3) != JNI_OK) return false;
    const jmethodID start = env->GetStaticMethodID(host, "start", "(Ljava/nio/ByteBuffer;J)V");
    const jobject buffer = env->NewDirectByteBuffer(&g_region, sizeof g_region);
    if (!start || !buffer) return false;
    env->CallStaticVoidMethod(host, start, buffer, static_cast<jlong>(reinterpret_cast<intptr_t>(&g_region)));
    return !env->ExceptionCheck();
}

DWORD WINAPI run(void*)
{
    const std::vector<Part> helper = parts();
    if (helper.empty()) {
        fail("A part of this trainer is missing or damaged. Get a fresh copy of Paradox.");
        return 0;
    }
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    for (int tries = 0; !env; ++tries) {
        Sleep(tries ? 500 : 50);
        if (tries == 240) fail(kUnsupported);
        const HMODULE jvm = GetModuleHandleW(L"jvm.dll");
        const auto created = jvm ? reinterpret_cast<CreatedVmsFn>(reinterpret_cast<void*>(GetProcAddress(jvm, "JNI_GetCreatedJavaVMs"))) : nullptr;
        jsize n = 0;
        if (!created || created(&vm, 1, &n) != JNI_OK || n < 1) continue;
        char name[] = "Paradox";
        JavaVMAttachArgs args{JNI_VERSION_1_8, name, nullptr};
        if (vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env), &args) != JNI_OK) env = nullptr;
    }
    bool ok = vm->GetEnv(reinterpret_cast<void**>(&g_tools), JVMTI_VERSION_1_2) == JNI_OK && g_tools;
    if (ok) {
        jvmtiCapabilities want{};
        want.can_redefine_classes = 1;
        ok = g_tools->AddCapabilities(&want) == JVMTI_ERROR_NONE;
    }
    jclass game = nullptr;
    for (int tries = 0; ok && !game; ++tries) {
        if (tries) Sleep(500);
        if (tries == 240) fail(kUnsupported);
        if (env->PushLocalFrame(64) != 0) break;
        game = static_cast<jclass>(env->PopLocalFrame(gameClass(env)));
    }
    if (ok && game) {
        g_region.block.text[0] = 0;
        g_region.block.state = 0;
        if (!startHelper(env, game, helper)) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            fail(kUnsupported);
        }
    } else fail(kUnsupported);
    vm->DetachCurrentThread();
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    g_self = self;
    DisableThreadLibraryCalls(self);
    // The game calls the helper's code from now on, so this module never leaves.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
    auto* slot = reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(self) + 0x28);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return FALSE;
    *slot = reinterpret_cast<uint64_t>(&g_region);
    VirtualProtect(slot, sizeof *slot, old, &old);
    const HANDLE thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
    if (!thread) return FALSE;
    CloseHandle(thread);
    return TRUE;
}
