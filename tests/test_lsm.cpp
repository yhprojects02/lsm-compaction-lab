#include "../src/bloom.hpp"
#include "../src/lsm_engine.hpp"

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace lsm;

void test_bloom_filter_accuracy() {
    BloomFilter bf(500, 10);
    for (int i = 0; i < 500; ++i) {
        bf.add("key:" + std::to_string(i));
    }
    for (int i = 0; i < 500; ++i) {
        assert(bf.might_contain("key:" + std::to_string(i)));
    }
    int fp = 0;
    for (int i = 500; i < 2500; ++i) {
        if (bf.might_contain("key:" + std::to_string(i))) ++fp;
    }
    double fp_rate = static_cast<double>(fp) / 2000.0;
    std::cout << "[PASS] test_bloom_filter_accuracy (0% FN, " << (fp_rate * 100.0) << "% FP)\n";
    assert(fp_rate < 0.03);
}

void test_leveled_vs_tiered_state_equivalence() {
    EngineConfig lc;
    lc.strategy = CompactionStrategy::Leveled;
    lc.memtable_limit = 16;
    lc.bloom_bpk = 10;

    EngineConfig tc = lc;
    tc.strategy = CompactionStrategy::SizeTiered;

    LSMEngine leveled(lc);
    LSMEngine tiered(tc);

    for (int i = 0; i < 220; ++i) {
        std::string k = "order:" + std::to_string(i % 75);
        if (i % 7 == 0) {
            leveled.del(k);
            tiered.del(k);
        } else {
            std::string v = "val_" + std::to_string(i);
            leveled.put(k, v);
            tiered.put(k, v);
        }
    }

    auto state_l = leveled.materialize_live_state();
    auto state_t = tiered.materialize_live_state();
    assert(state_l == state_t);

    for (int i = 0; i < 75; ++i) {
        std::string k = "order:" + std::to_string(i);
        auto tl = leveled.lookup(k);
        auto tt = tiered.lookup(k);
        assert(tl.found == tt.found);
        assert(tl.value == tt.value);
    }
    std::cout << "[PASS] test_leveled_vs_tiered_state_equivalence (" << state_l.size() << " live keys match)\n";
}

void test_bloom_reduces_disk_reads() {
    auto sim_off = run_comparison_simulation("missing-read-flood", 300, 24, 0);
    auto sim_on = run_comparison_simulation("missing-read-flood", 300, 24, 12);

    assert(sim_on.leveled_probes.disk_reads < sim_off.leveled_probes.disk_reads);
    assert(sim_on.tiered_probes.disk_reads < sim_off.tiered_probes.disk_reads);
    assert(sim_on.leveled_probes.bloom_saved_pct > 50.0);

    std::cout << "[PASS] test_bloom_reduces_disk_reads (Leveled reads "
              << sim_off.leveled_probes.disk_reads << " -> " << sim_on.leveled_probes.disk_reads
              << ", saved " << sim_on.leveled_probes.bloom_saved_pct << "%)\n";
}

void test_tombstone_shadows_older_level() {
    EngineConfig cfg;
    cfg.strategy = CompactionStrategy::Leveled;
    cfg.memtable_limit = 8;
    cfg.bloom_bpk = 10;

    LSMEngine engine(cfg);
    engine.put("order:0001", "initial");
    for (int i = 2; i <= 40; ++i) {
        engine.put("order:" + std::to_string(i), "v" + std::to_string(i));
    }
    engine.del("order:0001");
    auto tr = engine.lookup("order:0001");
    assert(!tr.found);
    assert(tr.deleted);
    std::cout << "[PASS] test_tombstone_shadows_older_level\n";
}

int main() {
    test_bloom_filter_accuracy();
    test_leveled_vs_tiered_state_equivalence();
    test_bloom_reduces_disk_reads();
    test_tombstone_shadows_older_level();
    std::cout << "All 4 C++20 LSM-Tree unit tests passed.\n";
    return 0;
}
