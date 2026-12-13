// Binary message encoding for Paradox peer traffic (little endian, bounds-checked).
// Header-only.
#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace sc::wire {

constexpr uint32_t kMagic    = 0x30334353; // "SC30"
constexpr uint16_t kProtocol = 1;
constexpr int      kChannel  = 0x5C30;     // default ISteamNetworkingMessages channel (cfg "sync.channel")

enum class Type : uint8_t {
    Hello = 1,      // version/build/sig fingerprint, display name, role
    Welcome,        // host -> client: session id, accepted?, reason, host settings, current seq
    Goodbye,
    Heartbeat,      // tick, paused, ping timestamp
    HeartbeatAck,
    CmdRequest,     // client -> host: please sequence this command
    CmdCommit,      // host -> all: sequenced command with execution point
    CmdAck,         // peer -> host: command <seq> applied (or failed) at tick
    CmdReject,      // host -> requester: refused (reason)
    Barrier,        // host -> all: "pause and confirm you are at tick T" (safe-apply mode)
    BarrierReady,   // peer -> host: paused at tick T
    BarrierRelease, // host -> all: resume
    HashReport,     // peer -> host: per-section digests at tick T
    HashDetail,     // host -> peer: send per-entry hashes for section S at tick T
    HashDetailReply,
    RepairData,     // host -> peer: authoritative snapshot of entries (applied as a command)
    Notice,         // free text shown in every peer's event log
};

struct Header {
    uint32_t magic;
    uint16_t protocol;
    uint8_t  type;
    uint8_t  flags;
    uint32_t session;   // random id chosen by the host; 0 before Welcome
    uint32_t size;      // payload bytes following the header
};
static_assert(sizeof(Header) == 16, "wire header must be 16 bytes");

class Writer {
public:
    explicit Writer(Type t, uint32_t session = 0) {
        Header h{kMagic, kProtocol, (uint8_t)t, 0, session, 0};
        buf_.resize(sizeof(Header));
        std::memcpy(buf_.data(), &h, sizeof h);
    }
    Writer() = default; // raw writer (no header), used for command payloads
    template <class T> Writer& pod(const T& v) { auto p = (const uint8_t*)&v; buf_.insert(buf_.end(), p, p + sizeof(T)); return *this; }
    Writer& u8(uint8_t v)   { return pod(v); }
    Writer& u16(uint16_t v) { return pod(v); }
    Writer& u32(uint32_t v) { return pod(v); }
    Writer& u64(uint64_t v) { return pod(v); }
    Writer& i32(int32_t v)  { return pod(v); }
    Writer& i64(int64_t v)  { return pod(v); }
    Writer& f32(float v)    { return pod(v); }
    Writer& f64(double v)   { return pod(v); }
    Writer& bytes(const void* p, size_t n) { u32((uint32_t)n); auto b = (const uint8_t*)p; buf_.insert(buf_.end(), b, b + n); return *this; }
    Writer& blob(const std::vector<uint8_t>& v) { return bytes(v.data(), v.size()); }
    Writer& str(std::string_view s) { return bytes(s.data(), s.size()); }
    // Finalise: patch header size (no-op for raw writers) and return the buffer.
    std::vector<uint8_t>& finish() {
        if (buf_.size() >= sizeof(Header) && hasHeader()) {
            uint32_t sz = (uint32_t)(buf_.size() - sizeof(Header));
            std::memcpy(buf_.data() + offsetof(Header, size), &sz, 4);
        }
        return buf_;
    }
    std::vector<uint8_t>& raw() { return buf_; }
private:
    bool hasHeader() const { uint32_t m; std::memcpy(&m, buf_.data(), 4); return m == kMagic; }
    std::vector<uint8_t> buf_;
};

class Reader {
public:
    Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    explicit Reader(const std::vector<uint8_t>& v) : p_(v.data()), n_(v.size()) {}
    // Parses and validates a header; on success the reader is positioned at the payload.
    bool header(Header& h) {
        if (!pod(h)) return false;
        if (h.magic != kMagic || h.protocol != kProtocol || h.size != n_ - pos_) { ok_ = false; return false; }
        return true;
    }
    template <class T> bool pod(T& v) { if (!ok_ || pos_ + sizeof(T) > n_) { ok_ = false; return false; } std::memcpy(&v, p_ + pos_, sizeof(T)); pos_ += sizeof(T); return true; }
    uint8_t  u8()  { uint8_t v = 0;  pod(v); return v; }
    uint16_t u16() { uint16_t v = 0; pod(v); return v; }
    uint32_t u32() { uint32_t v = 0; pod(v); return v; }
    uint64_t u64() { uint64_t v = 0; pod(v); return v; }
    int32_t  i32() { int32_t v = 0;  pod(v); return v; }
    int64_t  i64() { int64_t v = 0;  pod(v); return v; }
    float    f32() { float v = 0;    pod(v); return v; }
    double   f64() { double v = 0;   pod(v); return v; }
    std::vector<uint8_t> blob(size_t maxLen = 1u << 22) {
        uint32_t n = u32(); std::vector<uint8_t> out;
        if (!ok_ || n > maxLen || pos_ + n > n_) { ok_ = false; return out; }
        out.assign(p_ + pos_, p_ + pos_ + n); pos_ += n; return out;
    }
    std::string str(size_t maxLen = 4096) { auto b = blob(maxLen); return std::string(b.begin(), b.end()); }
    bool   ok() const { return ok_; }
    bool   done() const { return ok_ && pos_ == n_; }
    size_t remaining() const { return ok_ ? n_ - pos_ : 0; }
private:
    const uint8_t* p_;
    size_t n_, pos_ = 0;
    bool ok_ = true;
};
} // namespace sc::wire
