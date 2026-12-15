// Minimal test runner: see test_framework.h.
#include "test_framework.h"

#include <windows.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace paradox::test {

namespace {
struct Case {
    const char* name;
    std::function<void()> fn;
};
std::vector<Case>& cases()
{
    static std::vector<Case> c;
    return c;
}
int g_failures = 0;
int g_caseFailures = 0;
}  // namespace

Registrar::Registrar(const char* name, std::function<void()> fn) { cases().push_back({name, std::move(fn)}); }

void fail(const char* file, int line, const std::string& what)
{
    ++g_failures;
    ++g_caseFailures;
    const char* base = std::strrchr(file, '\\');
    if (!base) base = std::strrchr(file, '/');
    std::printf("    FAIL %s:%d: %s\n", base ? base + 1 : file, line, what.c_str());
    std::fflush(stdout);
}

int runAll(int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0, failedCases = 0;
    for (const Case& c : cases()) {
        if (filter && !std::strstr(c.name, filter)) continue;
        ++run;
        g_caseFailures = 0;
        std::printf("  %s\n", c.name);
        std::fflush(stdout);
        try {
            c.fn();
        } catch (const std::exception& e) {
            fail(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
        } catch (...) {
            fail(__FILE__, __LINE__, "unexpected exception");
        }
        if (g_caseFailures) ++failedCases;
    }
    std::printf("%d test%s, %d failed, %d failed check%s\n", run, run == 1 ? "" : "s", failedCases, g_failures,
                g_failures == 1 ? "" : "s");
    return failedCases ? 1 : 0;
}

std::filesystem::path repoRoot() { return std::filesystem::path(PARADOX_REPO_ROOT); }
std::filesystem::path testData() { return repoRoot() / "engine" / "tests" / "data"; }
std::filesystem::path workDir()
{
    std::filesystem::path p(PARADOX_TEST_WORK);
    std::filesystem::create_directories(p);
    return p;
}

std::string readText(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::filesystem::path targetExe()
{
    const std::filesystem::path dir = repoRoot() / "tools" / "paradox-re" / "tests" / "target";
    const std::filesystem::path exe = dir / "target.exe";
    std::error_code ec;
    // built already, and not older than its source (the tests need the target's newest commands)
    if (std::filesystem::is_regular_file(exe, ec)) {
        const auto built = std::filesystem::last_write_time(exe, ec);
        std::error_code ec2;
        const auto source = std::filesystem::last_write_time(dir / "target.cpp", ec2);
        if (ec || ec2 || built >= source) return exe;
    }
    std::printf("    building %s with build.bat\n", exe.string().c_str());
    std::fflush(stdout);
    std::wstring cmd = L"cmd.exe /c \"\"" + (dir / "build.bat").wstring() + L"\"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.wstring().c_str(), &si, &pi))
        return {};
    WaitForSingleObject(pi.hProcess, 5 * 60 * 1000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return std::filesystem::is_regular_file(exe, ec) ? exe : std::filesystem::path();
}

void writeText(const std::filesystem::path& p, const std::string& text)
{
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << text;
}

}  // namespace paradox::test

int main(int argc, char** argv) { return paradox::test::runAll(argc, argv); }
