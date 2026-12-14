// The installer's payload: the app's files in one compressed block, embedded in Paradox-Setup.exe
// as a resource. Built by paradox_pack at build time, read back by the installer.
//
//   "PDXPACK1" | u64 raw size | u32 CRC-32 of the raw bytes | LZMS-compressed raw bytes
//   raw: u32 file count, then per file: u32 path length, the path (UTF-8, '/' separators,
//        relative), u64 size, the bytes
//
// Compression is Windows' own Compression API (cabinet.dll), so nothing is bundled for it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace paradox::setup {

struct PackFile {
    std::string path;            // relative, '/' separators
    std::vector<uint8_t> data;
};

uint32_t Crc32(const uint8_t* data, size_t size);
// True for a relative path that stays inside the install folder: no drive, no leading slash, no
// ".." or empty part, no characters Windows refuses in a file name.
bool SafeRelPath(const std::string& path);

bool WritePack(const std::vector<PackFile>& files, std::vector<uint8_t>& out, std::string& err);
bool ReadPack(const uint8_t* data, size_t size, std::vector<PackFile>& out, std::string& err);

}  // namespace paradox::setup
