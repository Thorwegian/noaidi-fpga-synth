// external_heap.hpp — the PSRAM for what malloc() would place in the internal
// RAM: a scope for malloc() itself, and an allocator for a container
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#pragma once

#include <cstddef>
#include <cstdlib>

#include "esp_heap_caps.h"
#include "sdkconfig.h"

// While one of these lives, malloc() places every block in the PSRAM, the
// small ones too: the graph and what its build needs, which the internal
// RAM has no room for beside the firmware's own
// (docs.espressif.com, "Support for External RAM": the size limit under
// which a block goes to internal memory first).
class ExternalHeap {
public:
    ExternalHeap() {
        heap_caps_malloc_extmem_enable(0);
    }
    ~ExternalHeap() {
        heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
    }
    ExternalHeap(const ExternalHeap &)            = delete;
    ExternalHeap &operator=(const ExternalHeap &) = delete;
};

// A container's storage in the PSRAM, whatever its size: for a buffer that
// is filled and emptied in sequence (docs/firmware_architecture.md, "The
// two kinds of RAM"). Without the block the firmware stops, as it does when
// operator new has none.
template <typename T>
struct ExternalAllocator {
    using value_type = T;

    ExternalAllocator() = default;
    template <typename U>
    constexpr ExternalAllocator(const ExternalAllocator<U> &) {}

    T *allocate(std::size_t count) {
        void *const block =
                heap_caps_malloc(count * sizeof(T), MALLOC_CAP_SPIRAM);
        if (block == nullptr) {
            abort();
        }
        return static_cast<T *>(block);
    }

    void deallocate(T *block, std::size_t) {
        heap_caps_free(block);
    }

    template <typename U>
    constexpr bool operator==(const ExternalAllocator<U> &) const {
        return true;
    }
};
