#pragma once

#include <cstdint>

namespace sixfold::test {

class AllocationScope {
public:
    AllocationScope();
    ~AllocationScope();
    AllocationScope(const AllocationScope&) = delete;
    AllocationScope& operator=(const AllocationScope&) = delete;

    std::uint64_t allocations() const;
    std::uint64_t deallocations() const;

private:
    std::uint64_t allocations_at_start_;
    std::uint64_t deallocations_at_start_;
};

}
