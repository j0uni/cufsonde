// SPDX-License-Identifier: GPL-3.0-or-later
// ChannelBook: stored channels + channels of the SondeHub import.
#include <cstdio>

#include "channel_book.hpp"
#include "check.hpp"

using namespace cuf;
using namespace cuf::app;

static Channel ch(std::uint32_t hz, SondeType type, bool active, const char *name = "") {
    Channel c;
    c.frequencyHz = hz;
    c.type = type;
    c.active = active;
    c.launchsite.assign(name);
    return c;
}

int main() {
    const std::uint32_t t0 = 0xFFFF0000u;  // the clock wraps during the test
    ChannelBook book;
    CHECK(book.list().empty() && book.scannedCount() == 0);

    book.setStored({ch(403000000, SondeType::Rs41, true, "Jokioinen"), ch(402700000, SondeType::Dfm, false)});
    CHECK(book.storedCount() == 2 && book.foundCount() == 0 && book.scannedCount() == 1);

    // Covered by an active stored channel: not added. Other type or frequency: added.
    CHECK(!book.note(403002000, SondeType::Rs41, "V1234567", t0));
    CHECK(book.note(403002000, SondeType::Dfm, "D17001234", t0));
    CHECK(book.note(405100000, SondeType::Rs41, "V7654321", t0 + 1000));
    CHECK(book.note(402700000, SondeType::Dfm, "", t0 + 1000));  // the stored one is inactive
    CHECK(!book.note(0, SondeType::Rs41, "X", t0));
    {
        const std::vector<Channel> list = book.list();
        CHECK(list.size() == 5 && book.scannedCount() == 4);
        CHECK(list[0].launchsite.view() == "Jokioinen" && list[0].active && !list[1].active);
        CHECK(list[2].frequencyHz == 403002000 && list[2].type == SondeType::Dfm && list[2].active);
        CHECK(list[2].launchsite.view() == "@D17001234");
        CHECK(list[3].launchsite.view() == "@V7654321" && list[4].launchsite.view() == "@found");
    }

    // Seen again: no list change unless the label changes; M10, M20 and M10M20 are one family.
    CHECK(!book.note(405101500, SondeType::Rs41, "V7654321", t0 + 60000));
    CHECK(book.note(405100000, SondeType::Rs41, "V1111111", t0 + 60000));
    CHECK(!book.note(405100000, SondeType::Rs41, "", t0 + 60000));
    CHECK(book.list()[3].launchsite.view() == "@V1111111");
    CHECK(book.note(404000000, SondeType::M10, "M1", t0 + 60000));
    CHECK(!book.note(404000000, SondeType::M10M20, "M1", t0 + 60000));
    CHECK(ChannelBook::sameFamily(SondeType::M20, SondeType::M10) && !ChannelBook::sameFamily(SondeType::M20, SondeType::Rs41));

    // Expiry: 30 min after the last note, across the clock wrap.
    CHECK(!book.expire(t0 + ChannelBook::kExpiryMs - 1));
    CHECK(book.expire(t0 + ChannelBook::kExpiryMs) && book.foundCount() == 3);        // the DFM of t0
    CHECK(book.expire(t0 + 1000 + ChannelBook::kExpiryMs) && book.foundCount() == 2);  // "@found"
    CHECK(!book.expire(t0 + 60000 + ChannelBook::kExpiryMs - 1));

    // A longer age than the usual one, for a long import interval.
    CHECK(!book.expire(t0 + 60000 + ChannelBook::kExpiryMs, 2 * ChannelBook::kExpiryMs));

    // A stored channel that comes to cover a found one takes its place: no duplicate.
    CHECK(book.found().size() == 2 && book.found()[0].frequencyHz == 405100000);
    book.setStored({ch(405100000, SondeType::Rs41, true)});
    CHECK(book.foundCount() == 1 && book.list().size() == 2 && book.scannedCount() == 2);
    CHECK(!book.note(405100000, SondeType::Rs41, "V2", t0 + 60000) && book.foundCount() == 1);

    // Full: the one not seen for the longest time makes room.
    CHECK(book.clearFound() && !book.clearFound());
    book.setStored({});
    for (std::uint32_t i = 0; i < ChannelBook::kMaxFound; ++i) CHECK(book.note(400100000 + i * 100000, SondeType::Rs41, "A", 1000 + i));
    CHECK(!book.note(400100000, SondeType::Rs41, "A", 5000));  // refresh the first
    CHECK(book.note(405900000, SondeType::Rs41, "B", 6000));
    CHECK(book.foundCount() == ChannelBook::kMaxFound);
    {
        const std::vector<Channel> list = book.list();
        bool first = false, second = false;
        for (const Channel &c : list) {
            first = first || c.frequencyHz == 400100000;
            second = second || c.frequencyHz == 400200000;
        }
        CHECK(first && !second && list.back().frequencyHz == 405900000);
    }

    std::printf("CUFSonde channel book: %d checks passed\n", g_checks);
}
