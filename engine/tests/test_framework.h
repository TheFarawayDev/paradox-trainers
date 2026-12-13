// A minimal test framework for the engine tests (no third-party code).
//
//   TEST(json_numbers) { CHECK(x == 1); CHECK_EQ(a, b); }
//   int main() { return paradox::test::runAll(); }   (provided by test_framework.cpp)
#pragma once
#include <cstdio>
#include <filesystem>
#include <functional>
#include <sstream>
#include <string>

namespace paradox::test {

struct Registrar {
    Registrar(const char* name, std::function<void()> fn);
};

void fail(const char* file, int line, const std::string& what);
int runAll(int argc, char** argv);

std::filesystem::path repoRoot();     // the repository root
std::filesystem::path testData();     // engine/tests/data
std::filesystem::path workDir();      // a scratch folder in the build tree (created on demand)
std::string readText(const std::filesystem::path& p);
// tools/paradox-re/tests/target/target.exe, built with its build.bat when missing ("" on failure).
std::filesystem::path targetExe();
void writeText(const std::filesystem::path& p, const std::string& text);

template <class A, class B>
std::string describe(const A& a, const B& b)
{
    std::ostringstream os;
    os << "got [" << a << "], expected [" << b << "]";
    return os.str();
}

}  // namespace paradox::test

#define PX_CAT2(a, b) a##b
#define PX_CAT(a, b) PX_CAT2(a, b)
#define TEST(name)                                                                         \
    static void name();                                                                    \
    static ::paradox::test::Registrar PX_CAT(reg_, name)(#name, &name);                    \
    static void name()
#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) ::paradox::test::fail(__FILE__, __LINE__, "CHECK(" #cond ")");        \
    } while (0)
#define CHECK_MSG(cond, msg)                                                               \
    do {                                                                                   \
        if (!(cond)) ::paradox::test::fail(__FILE__, __LINE__, std::string("CHECK(" #cond ") ") + (msg)); \
    } while (0)
#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto pa_ = (a);   /* copies: (a) may name a member of a temporary */                                                             \
        const auto pb_ = (b);                                                             \
        if (!(pa_ == pb_))                                                                 \
            ::paradox::test::fail(__FILE__, __LINE__, std::string(#a " == " #b ": ") +     \
                                                          ::paradox::test::describe(pa_, pb_)); \
    } while (0)
#define REQUIRE(cond)                                                                      \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            ::paradox::test::fail(__FILE__, __LINE__, "REQUIRE(" #cond ")");               \
            return;                                                                        \
        }                                                                                  \
    } while (0)
