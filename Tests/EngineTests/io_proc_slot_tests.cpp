#include "doctest/doctest.h"

#include "io_proc_slot.hpp"

using sixfold::engine::IOCycle;
using sixfold::engine::IOProcSlot;

namespace {

struct Seen {
    int calls = 0;
    std::size_t frames = 0;
};

void record(void* ctx, const IOCycle& cycle) {
    Seen& seen = *static_cast<Seen*>(ctx);
    seen.calls += 1;
    seen.frames = cycle.frames;
}

}

TEST_CASE("IOProc slot forwards cycles while active and ignores them once retired") {
    Seen seen;
    IOProcSlot slot(&record, &seen);
    IOCycle cycle{};
    cycle.frames = 512;

    slot.invoke(cycle);
    CHECK(seen.calls == 1);
    CHECK(seen.frames == 512);
    CHECK(slot.active());

    slot.retire();
    cycle.frames = 256;
    slot.invoke(cycle);
    slot.invoke(cycle);
    CHECK(seen.calls == 1);
    CHECK(seen.frames == 512);
    CHECK_FALSE(slot.active());
}
