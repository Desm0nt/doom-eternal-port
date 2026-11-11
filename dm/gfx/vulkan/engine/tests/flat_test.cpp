// [ETERNAL xlat] host test: xflat::U64Map / SmallQueue / FreeListAlloc against the std containers they replace.
// clang++ -std=c++17 -O1 -UNDEBUG -I.. -o flat_test flat_test.cpp && ./flat_test
#include "xbg_flat.h"
#include <cassert>
#include <cstdio>
#include <deque>
#include <map>
#include <random>
#include <unordered_map>
int main() {
    std::mt19937_64 r(7); xflat::U64Map<uint32_t> m; std::unordered_map<uint64_t, uint32_t> ref; uint64_t ops = 0;
    for (int round = 0; round < 2000000; round++) {
        const uint64_t k = 0x1000 + (r() % 20000) * 8; const int op = int(r() % 3);
        if (op == 0) { m[k] += 1; ref[k] += 1; }
        else if (op == 1) { const bool a = m.erase(k), b = ref.erase(k) != 0; assert(a == b); }
        else { uint32_t *f = m.find(k); auto g = ref.find(k); assert((f != nullptr) == (g != ref.end())); if (f) assert(*f == g->second); }
        assert(m.size() == ref.size()); ++ops;
    }
    for (auto &e : ref) { uint32_t *f = m.find(e.first); assert(f && *f == e.second); }
    xflat::SmallQueue<int> q; std::deque<int> dq;
    for (int i = 0; i < 1000000; i++) {
        const int op = int(r() % 3);
        if (op < 2) { q.push_back(i); dq.push_back(i); } else if (!dq.empty()) { q.pop_front(); dq.pop_front(); }
        assert(q.size() == dq.size()); for (std::size_t k = 0; k < dq.size() && k < 4; k++) assert(q[k] == dq[k]); if (!dq.empty()) assert(q[dq.size() - 1] == dq.back());
    }
    {   // a queue that never drains (an epoch without resets): the consumed overflow must not accumulate
        xflat::SmallQueue<int> lq; std::deque<int> ld; std::size_t cap = 0;
        for (int i = 0; i < 3000000; i++) {
            lq.push_back(i); ld.push_back(i); if (ld.size() > 40 + std::size_t(r() % 8)) { lq.pop_front(); ld.pop_front(); }
            assert(lq.size() == ld.size() && lq[0] == ld.front() && lq[ld.size() - 1] == ld.back()); if (lq.overflow_capacity() > cap) cap = lq.overflow_capacity();
        }
        for (std::size_t k = 0; k < ld.size(); k++) assert(lq[k] == ld[k]);
        assert(cap < 4096);
    }
    std::map<uint64_t, int, std::less<uint64_t>, xflat::FreeListAlloc<std::pair<const uint64_t, int>>> fm; std::map<uint64_t, int> rm;
    for (int i = 0; i < 500000; i++) { const uint64_t k = r() % 5000; if (r() & 1) { fm[k] = i; rm[k] = i; } else { fm.erase(k); rm.erase(k); } assert(fm.size() == rm.size()); }
    auto a = fm.begin(); for (auto &e : rm) { assert(a->first == e.first && a->second == e.second); ++a; }
    std::printf("flat_test: OK (%llu map ops, final size %zu)\n", (unsigned long long)ops, m.size());
    return 0;
}
