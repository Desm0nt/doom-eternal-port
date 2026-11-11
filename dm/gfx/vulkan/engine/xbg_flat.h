// [ETERNAL xlat] Allocation-free containers for the per-query / per-report paths of the translation thread (docs/XLAT_CPU_2026-11-11.md).
// Behaviour is that of the std containers they replace; only the memory comes from a free list / one flat array.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

namespace xflat {

// Node allocator for std::map / std::set: single nodes come from a per-type, per-thread free list instead of malloc / free (scudo
// takes and releases a lock per call: ~40 % of the translator's allocator time was HybridMutex::unlock). The list keeps at most
// 65536 nodes; anything else goes to operator new / delete. Not thread-safe: the containers using it are touched only under the
// engine mutex (a plain static, no TLS lookup: tlsdesc_resolver_dynamic already shows in the translator's profile). The list is
// never destroyed: a global container using it may be destroyed after any function-local static at exit.
template<class T> struct FreeListAlloc {
    using value_type = T;
    FreeListAlloc() = default;
    template<class U> FreeListAlloc(const FreeListAlloc<U> &) {}
    static std::vector<void *> &fl() { static std::vector<void *> &v = *new std::vector<void *>; return v; }
    T *allocate(std::size_t n) {
        if (n == 1) { auto &v = fl(); if (!v.empty()) { void *p = v.back(); v.pop_back(); return static_cast<T *>(p); } }
        return static_cast<T *>(::operator new(n * sizeof(T)));
    }
    void deallocate(T *p, std::size_t n) {
        if (n == 1) { auto &v = fl(); if (v.size() < 65536) { v.push_back(p); return; } }
        ::operator delete(p);
    }
    template<class U> bool operator==(const FreeListAlloc<U> &) const { return true; }
    template<class U> bool operator!=(const FreeListAlloc<U> &) const { return false; }
};

// A queue with two elements inline (most counter epochs of Eternal hold one query) and a vector behind them; indices are logical
// (0 = the front). pop_front only moves the head; the storage is reused once the queue is empty, and the consumed part of the
// overflow vector is dropped when it is at least half of it (an epoch that is never reset and never drains must not grow).
template<class T> struct SmallQueue {
    T in[2]; std::vector<T> ov; uint32_t head = 0, n = 0;
    std::size_t overflow_capacity() const { return ov.capacity(); }
    std::size_t size() const { return n - head; }
    bool empty() const { return n == head; }
    T &operator[](std::size_t i) { const std::size_t k = head + i; return k < 2 ? in[k] : ov[k - 2]; }
    const T &operator[](std::size_t i) const { const std::size_t k = head + i; return k < 2 ? in[k] : ov[k - 2]; }
    void push_back(const T &e) { if (n < 2) in[n] = e; else ov.push_back(e); ++n; }
    void pop_front() {
        ++head; if (head == n) { head = n = 0; ov.clear(); return; }
        if (head >= 34 && std::size_t(head - 2) * 2 >= ov.size()) { ov.erase(ov.begin(), ov.begin() + (head - 2)); head = 2; n = uint32_t(2 + ov.size()); }
    }
};

// find() on an ordered map (std::map) for keys that mostly ascend: a few steps from the last position, lower_bound otherwise. Returns what
// m.find(k) would. Valid while nothing is inserted into or erased from the map between calls.
template<class M> struct Seek {
    M &m; typename M::iterator cur; bool have = false;
    explicit Seek(M &map) : m(map), cur(map.end()) {}
    typename M::iterator find(const typename M::key_type &k) {
        if (have && cur != m.end() && !(k < cur->first)) {
            for (int i = 0; i < 4 && cur != m.end() && cur->first < k; i++) ++cur;
            if (cur != m.end() && cur->first < k) cur = m.lower_bound(k);
        } else { cur = m.lower_bound(k); have = true; }
        return cur != m.end() && !(k < cur->first) ? cur : m.end();
    }
};

// Open-addressing map from a non-zero 64-bit key (guest addresses) to V: linear probing, backward-shift deletion, no per-entry
// allocation. Key 0 marks an empty cell (callers never use address 0).
template<class V> struct U64Map {
    std::vector<uint64_t> keys; std::vector<V> vals; std::size_t count = 0, mask = 0;
    static std::size_t h(uint64_t k) { k ^= k >> 29; k *= 0xbf58476d1ce4e5b9ull; k ^= k >> 32; return std::size_t(k); }
    void grow() {
        std::vector<uint64_t> ok; std::vector<V> ov; ok.swap(keys); ov.swap(vals);
        const std::size_t cap = ok.empty() ? 1024 : ok.size() * 2; keys.assign(cap, 0); vals.assign(cap, V{}); mask = cap - 1; count = 0;
        for (std::size_t i = 0; i < ok.size(); i++) if (ok[i]) { std::size_t j = h(ok[i]) & mask; while (keys[j]) j = (j + 1) & mask; keys[j] = ok[i]; vals[j] = std::move(ov[i]); ++count; }
    }
    V *find(uint64_t k) {
        if (!count) return nullptr;
        for (std::size_t j = h(k) & mask;; j = (j + 1) & mask) { if (keys[j] == k) return &vals[j]; if (!keys[j]) return nullptr; }
    }
    std::size_t count_of(uint64_t k) { return find(k) ? 1 : 0; }
    V &operator[](uint64_t k) {
        if ((count + 1) * 4 > keys.size() * 3) grow();
        std::size_t j = h(k) & mask; while (keys[j] && keys[j] != k) j = (j + 1) & mask;
        if (!keys[j]) { keys[j] = k; vals[j] = V{}; ++count; }
        return vals[j];
    }
    bool erase(uint64_t k) {
        if (!count) return false;
        std::size_t j = h(k) & mask; while (keys[j] != k) { if (!keys[j]) return false; j = (j + 1) & mask; }
        // backward shift: move later members of the probe run into the hole
        for (std::size_t i = j;;) {
            i = (i + 1) & mask; if (!keys[i]) break;
            const std::size_t home = h(keys[i]) & mask;
            const bool between = j <= i ? (home > j && home <= i) : (home > j || home <= i);
            if (!between) { keys[j] = keys[i]; vals[j] = std::move(vals[i]); j = i; }
        }
        keys[j] = 0; vals[j] = V{}; --count; return true;
    }
    std::size_t size() const { return count; }
    void clear() { keys.clear(); vals.clear(); count = 0; mask = 0; }
};

}  // namespace xflat
