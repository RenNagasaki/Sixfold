#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/version.hpp"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace {

// Clang may elide new/delete pairs whose result never escapes.
void* volatile escape_sink = nullptr;

}

TEST_CASE("version is 0.1.0") {
    CHECK(std::strcmp(sixfold::version(), "0.1.0") == 0);
}

TEST_CASE("AllocationScope counts new and vector growth") {
    sixfold::test::AllocationScope scope;

    int* value = new int(7);
    escape_sink = value;
    CHECK(scope.allocations() == 1);
    CHECK(scope.deallocations() == 0);
    delete value;
    CHECK(scope.deallocations() == 1);

    std::vector<int> values;
    values.reserve(4);
    escape_sink = values.data();
    values.reserve(16);
    escape_sink = values.data();
    CHECK(scope.allocations() == 3);
    CHECK(scope.deallocations() == 2);

    values = std::vector<int>();
    CHECK(scope.allocations() == 3);
    CHECK(scope.deallocations() == 3);
}

TEST_CASE("AllocationScope ignores allocations of other threads") {
    std::atomic<int> phase{0};
    // The thread exists before the scope because std::thread allocates on the creating thread.
    std::thread other([&phase] {
        while (phase.load() != 1) {
            std::this_thread::yield();
        }
        int* foreign = new int(1);
        escape_sink = foreign;
        delete foreign;
        phase.store(2);
    });

    std::uint64_t allocations = 0;
    std::uint64_t deallocations = 0;
    {
        sixfold::test::AllocationScope scope;
        phase.store(1);
        while (phase.load() != 2) {
            std::this_thread::yield();
        }
        allocations = scope.allocations();
        deallocations = scope.deallocations();
    }
    other.join();
    CHECK(allocations == 0);
    CHECK(deallocations == 0);
}
