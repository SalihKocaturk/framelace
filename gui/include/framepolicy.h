// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Frame deadline and local bitrate policies, adapted from Framelace RTX Lab 11
// (https://github.com/supsailor/framelace-rtx) by Pavel Rehsetov.
#pragma once
namespace framepolicy {
// Generated phases whose slot already passed: `late` microseconds past the
// first slot, `step` between slots, at most `count` phases.
constexpr int skip(long long late, long long step, int count) {
    return late <= 0 || step <= 0 ? 0 : late / step >= count ? count : int(late / step);
}
// Local PS5 1080p bitrate (kbps) for the next session: back off after packet
// loss, step up after a long clean run, stay within 15-50 Mbps.
constexpr int recommend(int start, int saved, int bad, int clean) {
    return bad >= 4 ? (start < 18750 ? 15000 : start * 4 / 5)
        : clean >= 300 && saved >= start ? (start > 47500 ? 50000 : start + 2500) : saved;
}
static_assert(skip(8332, 8333, 3) == 0 && skip(17100, 8333, 3) == 2 && skip(99000, 8333, 3) == 3, "deadline");
static_assert(recommend(30000, 30000, 4, 0) == 24000 && recommend(30000, 24000, 0, 300) == 24000
    && recommend(50000, 50000, 0, 300) == 50000, "rate");
}
