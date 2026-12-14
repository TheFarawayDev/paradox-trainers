// paradox_pack: builds the installer's payload at build time.
//
//   paradox_pack <out.bin> <root> <item>...
//
// Each item is a file or a folder under <root> (folders are taken whole). The output is written
// only when it differs from the file already there, so an unchanged payload does not rebuild the
// installer.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "install.h"
#include "pack.h"

namespace fs = std::filesystem;
using namespace paradox::setup;

namespace {

bool ReadFile(const fs::path& file, std::vector<uint8_t>& out)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

std::string RelPath(const fs::path& root, const fs::path& file)
{
    std::wstring rel = fs::relative(file, root).wstring();
    std::replace(rel.begin(), rel.end(), L'\\', L'/');
    return Narrow(rel);
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) {
        std::fprintf(stderr, "usage: paradox_pack <out.bin> <root> <item>...\n");
        return 2;
    }
    const fs::path out = argv[1], root = argv[2];
    std::vector<fs::path> list;
    std::error_code ec;
    for (int i = 3; i < argc; ++i) {
        const fs::path item = root / argv[i];
        if (fs::is_directory(item, ec)) {
            for (const auto& e : fs::recursive_directory_iterator(item, ec))
                if (e.is_regular_file(ec)) list.push_back(e.path());
        } else if (fs::is_regular_file(item, ec)) {
            list.push_back(item);
        } else {
            std::fprintf(stderr, "paradox_pack: %s is missing\n", Narrow(item.wstring()).c_str());
            return 1;
        }
    }
    std::vector<PackFile> files;
    size_t bytes = 0;
    for (const fs::path& file : list) {
        PackFile f;
        f.path = RelPath(root, file);
        if (!ReadFile(file, f.data)) {
            std::fprintf(stderr, "paradox_pack: cannot read %s\n", f.path.c_str());
            return 1;
        }
        bytes += f.data.size();
        files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](const PackFile& a, const PackFile& b) { return a.path < b.path; });

    std::vector<uint8_t> packed;
    std::string err;
    if (!WritePack(files, packed, err)) {
        std::fprintf(stderr, "paradox_pack: %s\n", err.c_str());
        return 1;
    }
    std::vector<uint8_t> current;
    if (ReadFile(out, current) && current == packed) {
        std::printf("paradox_pack: %zu files, %zu KB -> %zu KB (unchanged)\n", files.size(), bytes / 1024, packed.size() / 1024);
        return 0;
    }
    fs::create_directories(out.parent_path(), ec);
    std::ofstream o(out, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
    if (!o) {
        std::fprintf(stderr, "paradox_pack: cannot write %s\n", Narrow(out.wstring()).c_str());
        return 1;
    }
    std::printf("paradox_pack: %zu files, %zu KB -> %zu KB\n", files.size(), bytes / 1024, packed.size() / 1024);
    return 0;
}
