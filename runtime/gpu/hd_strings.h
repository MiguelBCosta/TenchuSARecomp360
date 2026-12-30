#pragma once
// Text written by the HD text mod on the stage selection, in one place so that it can be
// translated. ASCII only for now: the serif face has no accented letters yet.

namespace hd_strings {

static const char* const kStageNames[10] = {
    "Level 1 Punish The Evil Merchant",   "Level 2 Deliver The Secret Message",
    "Level 3 Rescue The Captive Ninja",   "Level 4 Cross The Checkpoint",
    "Level 5 Execute The Corrupt Minister", "Level 6 Infiltrate The Manji Cult",
    "Level 7 Destroy The Foreign Pirate", "Level 8 Cure The Princess",
    "Level 9 Reclaim The Castle",         "Level 10 Free The Princess",
};

// Ranks: the large labels under the stage name, then the small two-line ones.
static const char* const kRanks[5] = { "THUG", "NOVICE", "NINJA", "MASTER NINJA", "GRAND MASTER" };
static const char* const kSmallRanks[5][2] = {
    { "GRAND", "MASTER" }, { "MASTER", "NINJA" }, { "NINJA", "" }, { "NOVICE", "" }, { "THUG", "" },
};

} // namespace hd_strings
