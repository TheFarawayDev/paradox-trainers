// Countries area (FEATURES_SPEC 2.2, WP2): treasury, product stocks, "know all countries", revolt, and
// the C4 day enforcer (treasury floor, frozen approval).
//
// Payloads (wire::Writer raw mode, little endian):
//   kAddTreasury    0x0104  u16 cvp, f64 delta                       (|delta| <= 1e15, finite)
//   kAddProducts    0x0105  u16 cvp, i8 product (-1 = all), f32 amount
//   kRevealRegions  0x0106  u16 cvp
//   kRevolt         0x020A  u16 targetCvp                            [M]
// Rules: Own (Countries) for 0x0104..0x0106; Host (Countries) for kRevolt.
//
// Every apply re-validates the payload and runs on the sim thread (or under SimLock in single player);
// every game call is SEH-guarded. Nothing in here reads local-only state (player index, selection, UI).
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace sc::edits {
namespace {
using namespace detail;

constexpr const char* kLog = "edits";
constexpr double   kMaxTreasuryDelta = 1e15;
constexpr double   kMaxProductAmount = 1e12;   // same ceiling as kSetProduct
constexpr int      kMaxProducts = 12;          // the CRegion holds 12 product blocks
constexpr uint64_t kRegionSize = 0x1BDD8;      // CRegion allocation size (ctor 0x693A70)
// Region +0xA618: packed capital hex (x | y << 16), passed by the game's own revolt cheat (RE_NOTES).
constexpr uint64_t kRegionCapitalHex = 0xA618;
// treaty bitset slots +0x8A / +0x8B (pointer slots, verified at 5239CC..523A93): discovered / known.
constexpr uint64_t kDiscoveredSlot = 0x8A, kKnownSlot = 0x8B;

// ---------------------------------------------------------------- offsets
uint64_t TreasuryOffset() {
    if (sigs::Ok("off_treasury")) return sigs::Get("off_treasury");
    if (const game::Field* f = game::FindField("CVP", "treasury"); f && f->type == 10) return f->offset;
    return 0;
}

bool ProductsAvailable() {
    return SigAddr("wmdata_ptr") != 0 && game::ProductCount() > 0;
}

uintptr_t ProductStockAddr(uintptr_t region, int product) {
    const uint64_t block = SigOr("off_product_block", 0x14DA4);
    const uint64_t stride = SigOr("product_stride", 0x150);
    const uint64_t off = block + static_cast<uint64_t>(product) * stride;
    if (stride < 0x10 || off + sizeof(float) > kRegionSize) return 0;
    return region + static_cast<uintptr_t>(off);
}

// World-market product record i: *(float*)(*wmdata_ptr + 0x18 + i*0x84) > 0 marks an enabled product.
bool ProductEnabled(int product) {
    const uintptr_t slot = SigAddr("wmdata_ptr");
    uintptr_t wm = 0;
    if (!slot || !SafeRead(slot, wm) || !wm) return false;
    float v = 0.0f;
    if (!SafeRead(wm + 0x18 + static_cast<uintptr_t>(product) * 0x84, v)) return false;
    return std::isfinite(v) && v > 0.0f;
}

int ProductLimit() { return std::clamp(game::ProductCount(), 0, kMaxProducts); }

std::string ProductLabel(int product) {
    if (product < 0) return "every product";
    std::string n = product < ProductLimit() ? game::ProductName(product) : std::string();
    return n.empty() ? "product " + std::to_string(product) : n;
}

bool RevealAvailable() { return game::detail::g.gameNew != 0 && game::detail::g.off.treatyBitsets != 0; }
bool RevoltAvailable() { return SigAddr("revolt") && SigAddr("cmd_c6_set_rebel") && SigAddr("declare_war"); }

// ================================================================ kAddTreasury
bool ApplyAddTreasury(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const double delta = r.f64();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;
    if (!std::isfinite(delta) || std::fabs(delta) > kMaxTreasuryDelta) { error = "the amount must be finite and at most 1e15"; return false; }
    const uint64_t off = TreasuryOffset();
    if (!off) { error = "the treasury is unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    double cur = 0.0;
    if (!SafeRead(rec + off, cur)) { error = "the treasury could not be read"; return false; }
    const double next = cur + delta;
    if (!std::isfinite(next)) { error = "the new treasury is not a finite number"; return false; }
    if (!SafeWrite(rec + off, next)) { error = "the treasury write failed"; return false; }
    return true;
}

std::string DescribeAddTreasury(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const double delta = r.f64();
    if (!r.done()) return "Add to treasury (malformed)";
    if (delta < 0) return "Removed " + FormatMoney(-delta) + " from the treasury of " + RegionLabel(cvp);
    return "Added " + FormatMoney(delta) + " to the treasury of " + RegionLabel(cvp);
}

// ================================================================ kAddProducts
bool ApplyAddProducts(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    int8_t product = 0;
    r.pod(product);
    const float amount = r.f32();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;
    if (!ProductsAvailable()) { error = "product stocks are unavailable on this PC"; return false; }
    const int limit = ProductLimit();
    if (product < -1 || product >= limit) { error = Printf("product %d out of range", static_cast<int>(product)); return false; }
    if (!std::isfinite(amount) || std::fabs(amount) > kMaxProductAmount) { error = "the amount must be finite and at most 1e12"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    int changed = 0, failed = 0;
    for (int p = 0; p < limit; ++p) {
        if (product >= 0 && p != product) continue;
        if (!ProductEnabled(p)) continue;   // identical world-market data on every PC
        const uintptr_t at = ProductStockAddr(rec, p);
        float s = 0.0f;
        if (!at || !SafeRead(at, s)) { ++failed; continue; }
        if (!std::isfinite(s)) s = 0.0f;
        const double next = std::clamp(static_cast<double>(s) + static_cast<double>(amount), 0.0, kMaxProductAmount);
        if (!SafeWrite(at, static_cast<float>(next))) { ++failed; continue; }
        ++changed;
    }
    if (failed) { error = Printf("%d product stock%s could not be written", failed, failed == 1 ? "" : "s"); return false; }
    if (!changed) { error = product >= 0 ? ProductLabel(product) + " is not traded in this scenario" : "no product is traded in this scenario"; return false; }
    return true;
}

std::string DescribeAddProducts(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    int8_t product = 0;
    r.pod(product);
    const float amount = r.f32();
    if (!r.done()) return "Add products (malformed)";
    const std::string what = ProductLabel(product);
    if (amount < 0)
        return "Removed " + FormatNumber(-static_cast<double>(amount)) + " of " + what + " from " + RegionLabel(cvp);
    return "Added " + FormatNumber(static_cast<double>(amount)) + " of " + what + " to " + RegionLabel(cvp);
}

// ================================================================ kRevealRegions
// Sets bit i (region runtime index) in R's "discovered" and "known" bitsets for every region slot, as
// the game's developer cheat at 5239CC does. NULL slots get a zeroed u64[16] from game_new(0x80).
bool SetBitInSlot(uintptr_t slot, int bit, std::string& error) {
    uintptr_t bits = 0;
    if (!SafeRead(slot, bits)) { error = "bitset slot unreadable"; return false; }
    if (!bits) {
        uint64_t mem = 0;
        if (!SafeCall(game::detail::g.gameNew, &mem, uint64_t{0x80}) || !mem) { error = "the game could not allocate a bitset"; return false; }
        bits = static_cast<uintptr_t>(mem);
        if (!SafeWrite(slot, bits)) { error = "bitset slot write failed"; return false; }
    }
    const uintptr_t word = bits + static_cast<uintptr_t>(bit >> 6) * 8;
    uint64_t v = 0;
    if (!SafeRead(word, v)) { error = "bitset unreadable"; return false; }
    v |= 1ull << (bit & 63);
    if (!SafeWrite(word, v)) { error = "bitset write failed"; return false; }
    return true;
}

bool ApplyRevealRegions(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;
    if (!RevealAvailable()) { error = "revealing countries is unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    const uint64_t base = game::detail::g.off.treatyBitsets;
    const uintptr_t discovered = rec + static_cast<uintptr_t>(base + kDiscoveredSlot * 8);
    const uintptr_t known = rec + static_cast<uintptr_t>(base + kKnownSlot * 8);
    game::SimLock lock;
    const int maxIdx = std::min(game::RegionMaxIndex(), game::detail::kMaxRegions - 1);
    for (int i = 1; i <= maxIdx; ++i) {   // inclusive, like the cheat
        const uintptr_t other = game::RegionPtr(i);
        if (!other) continue;
        uint16_t bit = 0;
        if (!SafeRead(other + game::detail::g.off.regionIndex, bit) || bit == 0 || bit >= game::detail::kMaxRegions) continue;
        if (!SetBitInSlot(discovered, bit, error)) return false;
        if (!SetBitInSlot(known, bit, error)) return false;
    }
    return true;
}

std::string DescribeRevealRegions(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Discover all countries (malformed)";
    return "Every country is now known to " + RegionLabel(cvp);
}

// ================================================================ kRevolt [M]
bool ApplyRevolt(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error, "target");
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatCountries, idx, error)) return false;
    if (!RevoltAvailable()) { error = "revolts are unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    int32_t capital = 0;
    if (!SafeRead(rec + kRegionCapitalHex, capital)) { error = "the capital hex could not be read"; return false; }
    // SpawnRebelRegion(rcx region, dl 0, r8d packed capital hex, r9d 4) -> new region index (0 = none).
    uint64_t res = 0;
    if (!SafeCall(SigAddr("revolt"), &res, rec, uint64_t{0}, static_cast<uint64_t>(static_cast<uint32_t>(capital)), uint64_t{4})) {
        error = "the game faulted while starting the revolt";
        return false;
    }
    const int newIdx = static_cast<int32_t>(static_cast<uint32_t>(res));
    if (newIdx == 0) {
        // Vanilla: a second call with dl=1 and nothing else.
        if (!SafeCall(SigAddr("revolt"), &res, rec, uint64_t{1}, static_cast<uint64_t>(static_cast<uint32_t>(capital)), uint64_t{4})) {
            error = "the game faulted while starting the revolt";
            return false;
        }
        return true;
    }
    if (newIdx == idx) return true;
    if (newIdx < 0 || newIdx > game::RegionMaxIndex()) { error = Printf("the game returned an invalid rebel region %d", newIdx); return false; }
    const uintptr_t rebel = game::RegionPtr(newIdx);
    if (!rebel) { error = "the rebel region record is missing"; return false; }
    // ActivateRebelRegion(rcx rebel, dl 1, r8d target idx, r9d rebel idx), then DeclareWar(rebel, 1, target, 0, 0).
    if (!SafeCallVoid(SigAddr("cmd_c6_set_rebel"), rebel, uint64_t{1}, static_cast<uint64_t>(idx), static_cast<uint64_t>(newIdx))) {
        error = "the game faulted while activating the rebel country";
        return false;
    }
    uint64_t ignored = 0;
    if (!SafeCall(SigAddr("declare_war"), &ignored, rebel, uint64_t{1}, static_cast<uint64_t>(idx), uint64_t{0}, uint64_t{0})) {
        error = "the game faulted while the rebels declared war";
        return false;
    }
    return true;
}

std::string DescribeRevolt(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Revolt (malformed)";
    return "Started a revolt in " + RegionLabel(cvp);
}

// ================================================================ C4 day enforcer (treasury floor, frozen approval)
const game::Field* ApprovalField(const char* name) {
    const game::Field* f = game::FindField("CVP", name);
    return (f && f->type == 3 && f->offset + sizeof(float) <= kRegionSize) ? f : nullptr;
}

void CountryDayEnforcer(int32_t) {
    const mods::ModState& s = mods::State();
    if (s.regions.empty()) return;
    const uint64_t treasuryOff = TreasuryOffset();
    const game::Field* civ = ApprovalField("civapproval");
    const game::Field* mil = ApprovalField("milapproval");
    for (const auto& [cvp, m] : s.regions) {
        if (!(m.flags & (mods::kModTreasuryFloor | mods::kModFreezeApproval))) continue;
        const int idx = game::RegionIndexFromCvp(cvp);
        if (idx <= 0 || idx > game::RegionMaxIndex() || !game::RegionActive(idx)) continue;
        const uintptr_t rec = game::RegionPtr(idx);
        if (!rec) continue;
        if ((m.flags & mods::kModTreasuryFloor) && treasuryOff && std::isfinite(m.treasuryFloor)) {
            double cur = 0.0;
            if (SafeRead(rec + treasuryOff, cur) && (!std::isfinite(cur) || cur < m.treasuryFloor))
                SafeWrite(rec + treasuryOff, m.treasuryFloor);
        }
        if (m.flags & mods::kModFreezeApproval) {
            if (civ) SafeWrite(rec + static_cast<uintptr_t>(civ->offset), std::clamp(m.civApproval, 0.0f, 1.0f));
            if (mil) SafeWrite(rec + static_cast<uintptr_t>(mil->offset), std::clamp(m.milApproval, 0.0f, 1.0f));
        }
    }
}

} // namespace

// ================================================================ registration
namespace detail {
void RegisterCountryCommands() {
    const sync::CommandType types[] = {
        {kAddTreasury,   "Add to treasury",         &ApplyAddTreasury,   &DescribeAddTreasury},
        {kAddProducts,   "Add products",            &ApplyAddProducts,   &DescribeAddProducts},
        {kRevealRegions, "Discover all countries",  &ApplyRevealRegions, &DescribeRevealRegions},
        {kRevolt,        "Revolt",                  &ApplyRevolt,        &DescribeRevolt},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    mods::AddDayEnforcer(&CountryDayEnforcer);
    SC_DEBUG(kLog, "country commands registered (treasury=%d products=%d reveal=%d revolt=%d)", TreasuryOffset() != 0,
             ProductsAvailable(), RevealAvailable(), RevoltAvailable());
}
} // namespace detail

// ================================================================ submitters (UI thread)
bool AddTreasury(int region, double delta, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(TreasuryOffset() != 0, "Treasury editing", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!std::isfinite(delta) || std::fabs(delta) > kMaxTreasuryDelta) { SetWhy(why, "the amount must be finite and at most 1e15"); return false; }
    if (delta == 0.0) { SetWhy(why, "the amount is zero"); return false; }
    if (!CheckAllowed(kCatCountries, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).f64(delta);
    return Send(kAddTreasury, w, why);
}

bool AddProducts(int region, int product, float amount, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(ProductsAvailable(), "Product stocks", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (product < -1 || product >= ProductLimit()) { SetWhy(why, Printf("product %d out of range", product)); return false; }
    if (!std::isfinite(amount) || std::fabs(amount) > kMaxProductAmount) { SetWhy(why, "the amount must be finite and at most 1e12"); return false; }
    if (amount == 0.0f) { SetWhy(why, "the amount is zero"); return false; }
    if (!CheckAllowed(kCatCountries, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).pod(static_cast<int8_t>(product)).f32(amount);
    return Send(kAddProducts, w, why);
}

bool RevealRegions(int region, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(RevealAvailable(), "Discover all countries", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatCountries, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp);
    return Send(kRevealRegions, w, why);
}

bool Revolt(int region, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(RevoltAvailable(), "Revolt", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why, "target")) return false;
    if (!CheckAllowed(kCatCountries, Rule::Host, region, why)) return false;
    wire::Writer w;
    w.u16(cvp);
    return Send(kRevolt, w, why);
}

} // namespace sc::edits
