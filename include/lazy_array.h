#pragma once
/**
 * Fixed-size array whose storage is allocated on first use. Header-only, host-tested
 * (test_lazy_array).
 *
 * Why: SonosDevice held `QueueItem queue[50]` (50 x 5 Strings) in every one of the 32
 * devices[] slots, but only the selected speaker ever has a queue loaded. Embedding
 * the array costs every slot the full footprint and runs 250 String constructors per
 * slot at boot and on every struct copy. This holds a pointer instead, so an unused
 * slot costs 4 bytes and copying it copies nothing.
 *
 * Contract:
 *   - ensure() allocates and default-constructs all N elements; false = out of memory.
 *   - operator[] allocates on first non-const access. If that allocation fails it
 *     returns a shared scratch element instead of null, so a caller that skipped
 *     ensure() cannot fault. Writes to the scratch element are lost, not stored.
 *   - const operator[] never allocates; an unallocated array reads as a shared
 *     default-constructed element.
 *   - Copy is deep (the struct that holds it is copied by value in sonos_discovery.cpp).
 *     Copying an unallocated array copies nothing; assigning one frees the target.
 *   - Not thread safe. The owner serialises access (SonosDevice: deviceMutex).
 * Storage comes from PSRAM on the device and from malloc on the host.
 */
#include <stddef.h>
#include <stdlib.h>
#include <new>
#ifdef ARDUINO
#include <esp_heap_caps.h>
#endif

namespace lazy_array_detail {
// Test hook: when set, replaces the allocator (return nullptr to force failure).
inline void* (*alloc_override)(size_t) = nullptr;
inline void* allocate(size_t bytes) {
    if (alloc_override) return alloc_override(bytes);
#ifdef ARDUINO
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
#else
    return malloc(bytes);
#endif
}
inline void release(void* p) {
#ifdef ARDUINO
    heap_caps_free(p);
#else
    free(p);
#endif
}
}  // namespace lazy_array_detail

template <class T, size_t N>
class LazyArray {
public:
    LazyArray() = default;
    ~LazyArray() { reset(); }

    LazyArray(const LazyArray& other) {
        if (other.p_ && ensure()) {
            for (size_t i = 0; i < N; i++) p_[i] = other.p_[i];
        }
    }
    LazyArray& operator=(const LazyArray& other) {
        if (this == &other) return *this;
        if (!other.p_) {
            reset();
        } else if (ensure()) {
            for (size_t i = 0; i < N; i++) p_[i] = other.p_[i];
        } else {
            reset();   // cannot hold a copy: end up empty rather than stale
        }
        return *this;
    }

    bool allocated() const { return p_ != nullptr; }

    bool ensure() {
        if (p_) return true;
        T* mem = static_cast<T*>(lazy_array_detail::allocate(sizeof(T) * N));
        if (!mem) return false;
        for (size_t i = 0; i < N; i++) new (&mem[i]) T();
        p_ = mem;
        return true;
    }

    T& operator[](size_t i) {
        if (!ensure()) {
            static T scratch;
            scratch = T();
            return scratch;
        }
        return p_[i];
    }
    const T& operator[](size_t i) const {
        if (!p_) {
            static const T empty{};
            return empty;
        }
        return p_[i];
    }

private:
    void reset() {
        if (!p_) return;
        for (size_t i = 0; i < N; i++) p_[i].~T();
        lazy_array_detail::release(p_);
        p_ = nullptr;
    }
    T* p_ = nullptr;
};
