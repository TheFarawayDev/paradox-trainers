// The permission decision of FEATURES_SPEC 1.3 as one pure function, shared by both sides:
//   edits::Allowed        (UI / submit side)  privileged = this PC is the host, actor = PlayerRegion()
//   edits::detail::Permit (apply side)        privileged = origin is the host's Steam id, actor = the
//                                             command's sourceRegion (CCommand+0x10)
// Every input is replicated or identical on every PC on the apply side, so every PC reaches the same
// verdict. No game or sync dependency, so the unit tests can check it directly.
#pragma once

#include "game/edits.h"
#include "game/mods.h"

#include <cstdint>

namespace sc::edits::perm {

enum class Verdict : uint8_t {
    Allow,
    HostOnly,         // rule Host and the actor is not the host
    CategoryOff,      // the host's policy does not allow this category for other players
    NotYourCountry,   // rule Own, target is not the actor's country and the policy does not widen it
};

struct Actor {
    bool multiplayer = false;   // single player: everything is allowed
    bool privileged = false;    // the host (or a command from the host)
    int  region = 0;            // the actor's own country (runtime index)
};

inline Verdict Decide(Rule rule, uint32_t category, int targetRegion, const Actor& who, const mods::Policy& pol) {
    if (rule == Rule::Local) return Verdict::Allow;
    if (!who.multiplayer) return Verdict::Allow;
    if (who.privileged) return Verdict::Allow;
    if (rule == Rule::Host) return Verdict::HostOnly;
    if ((pol.clientCategories & category) == 0) return Verdict::CategoryOff;
    if (rule == Rule::Own && targetRegion != who.region && !(pol.flags & mods::kPolicyClientsAnyCountry))
        return Verdict::NotYourCountry;
    return Verdict::Allow;
}

} // namespace sc::edits::perm
