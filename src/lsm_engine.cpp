#include "lsm_engine.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <random>
#include <sstream>
#include <unordered_set>

namespace lsm {

namespace {

std::string format_key(int idx) {
    std::ostringstream oss;
    oss << "order:" << std::setw(4) << std::setfill('0') << idx;
    return oss.str();
}

std::string format_value(int op_idx, int key_idx) {
    std::ostringstream oss;
    oss << "payload_v" << op_idx << "_k" << key_idx << "_region_my_sg";
    return oss.str();
}

struct GeneratedWorkload {
    std::vector<std::tuple<bool, std::string, std::string>> ops;
    std::vector<std::string> probe_keys;
    std::vector<std::string> sample_existing;
    std::vector<std::string> sample_deleted;
    std::vector<std::string> sample_missing;
};

GeneratedWorkload build_workload(const WorkloadPreset& preset, int operations) {
    GeneratedWorkload w;
    std::mt19937_64 rng(preset.seed + static_cast<std::uint64_t>(operations) * 131ULL);
    std::uniform_real_distribution<double> prob(0.0, 1.0);

    std::vector<int> known_keys;
    std::unordered_set<int> known_set;
    std::unordered_set<int> deleted_set;
    int next_seq_key = 1;

    auto pick_hot_or_uniform = [&](int max_k) -> int {
        if (max_k <= 1) return 1;
        if (preset.zipf_hot_keys && prob(rng) < 0.72) {
            int hot_band = std::max(1, std::min(18, max_k));
            return 1 + static_cast<int>(rng() % static_cast<std::uint64_t>(hot_band));
        }
        return 1 + static_cast<int>(rng() % static_cast<std::uint64_t>(max_k));
    };

    for (int i = 0; i < operations; ++i) {
        double r = prob(rng);
        if (!known_keys.empty() && r < preset.delete_ratio) {
            int k = known_keys[rng() % known_keys.size()];
            w.ops.emplace_back(true, format_key(k), "");
            deleted_set.insert(k);
        } else if (!known_keys.empty() && r < preset.delete_ratio + preset.update_ratio) {
            int k = pick_hot_or_uniform(static_cast<int>(known_keys.size()));
            w.ops.emplace_back(false, format_key(k), format_value(i + 1, k));
            deleted_set.erase(k);
        } else {
            int k = (next_seq_key <= preset.keyspace)
                        ? next_seq_key++
                        : pick_hot_or_uniform(preset.keyspace);
            w.ops.emplace_back(false, format_key(k), format_value(i + 1, k));
            if (known_set.insert(k).second) {
                known_keys.push_back(k);
            }
            deleted_set.erase(k);
        }
    }

    double missing_share = (preset.id == "missing-read-flood") ? 0.85 : 0.60;
    int probe_count = 160;
    for (int p = 0; p < probe_count; ++p) {
        if (!known_keys.empty() && prob(rng) >= missing_share) {
            int k = known_keys[rng() % known_keys.size()];
            w.probe_keys.push_back(format_key(k));
        } else if (p % 3 == 0) {
            int miss_k = preset.keyspace + 100 + (p % 250);
            w.probe_keys.push_back(format_key(miss_k));
        } else {
            int in_range = 1 + (p * 7) % std::max(10, preset.keyspace);
            w.probe_keys.push_back(format_key(in_range) + "-miss");
        }
    }

    for (int k : known_keys) {
        if (!deleted_set.count(k) && w.sample_existing.size() < 4) {
            w.sample_existing.push_back(format_key(k));
        }
    }
    for (int k : deleted_set) {
        if (w.sample_deleted.size() < 3) {
            w.sample_deleted.push_back(format_key(k));
        }
    }
    w.sample_missing.push_back("order:0042-miss");
    w.sample_missing.push_back("order:0088-miss");
    w.sample_missing.push_back(format_key(preset.keyspace + 105));
    return w;
}

} // namespace

LSMEngine::LSMEngine(EngineConfig cfg)
    : cfg_(cfg), levels_(kMaxLevels) {}

void LSMEngine::put(const std::string& key, const std::string& value) {
    ++seq_;
    Entry e{key, value, seq_, false};
    logical_bytes_written_ += e.byte_size();
    memtable_[key] = std::move(e);
    if (memtable_.size() >= cfg_.memtable_limit) {
        flush_memtable();
    }
}

void LSMEngine::del(const std::string& key) {
    ++seq_;
    Entry e{key, "", seq_, true};
    logical_bytes_written_ += e.byte_size();
    memtable_[key] = std::move(e);
    if (memtable_.size() >= cfg_.memtable_limit) {
        flush_memtable();
    }
}

SSTable LSMEngine::build_sstable(int level, std::vector<Entry> entries) {
    SSTable sst;
    sst.id = next_table_id_++;
    sst.level = level;
    sst.created_seq = seq_;
    sst.bloom = BloomFilter(entries.size(), cfg_.bloom_bpk);

    std::size_t bytes = 0;
    for (const auto& e : entries) {
        sst.bloom.add(e.key);
        bytes += e.byte_size();
        if (e.is_tombstone) {
            ++sst.tombstone_count;
        } else {
            ++sst.live_count;
        }
    }
    if (!entries.empty()) {
        sst.min_key = entries.front().key;
        sst.max_key = entries.back().key;
    }
    sst.size_bytes = bytes;
    sst.entries = std::move(entries);
    physical_bytes_written_ += sst.size_bytes;
    return sst;
}

void LSMEngine::flush_memtable() {
    if (memtable_.empty()) return;
    std::vector<Entry> entries;
    entries.reserve(memtable_.size());
    for (auto& [k, e] : memtable_) {
        entries.push_back(std::move(e));
    }
    memtable_.clear();
    levels_[0].push_back(build_sstable(0, std::move(entries)));
    ++flush_count_;
    maybe_compact();
}

bool LSMEngine::ranges_overlap(const SSTable& a, const SSTable& b) {
    if (a.entries.empty() || b.entries.empty()) return false;
    return !(a.max_key < b.min_key || b.max_key < a.min_key);
}

bool LSMEngine::has_tables_below(int level) const {
    for (int l = level + 1; l < kMaxLevels; ++l) {
        if (!levels_[l].empty()) return true;
    }
    return false;
}

std::vector<Entry> LSMEngine::merge_tables(const std::vector<SSTable>& tables,
                                           bool drop_tombstones,
                                           std::size_t& tombstones_dropped,
                                           std::size_t& shadowed_dropped) {
    std::map<std::string, Entry> latest;
    for (const auto& t : tables) {
        for (const auto& e : t.entries) {
            auto it = latest.find(e.key);
            if (it == latest.end()) {
                latest.emplace(e.key, e);
            } else {
                ++shadowed_dropped;
                if (e.seq > it->second.seq) {
                    it->second = e;
                }
            }
        }
    }

    std::vector<Entry> out;
    out.reserve(latest.size());
    for (auto& [k, e] : latest) {
        if (drop_tombstones && e.is_tombstone) {
            ++tombstones_dropped;
            continue;
        }
        out.push_back(std::move(e));
    }
    return out;
}

void LSMEngine::maybe_compact() {
    if (cfg_.strategy == CompactionStrategy::Leveled) {
        compact_leveled();
    } else {
        compact_size_tiered();
    }
}

void LSMEngine::compact_leveled() {
    if (static_cast<int>(levels_[0].size()) >= cfg_.l0_trigger) {
        std::vector<SSTable> inputs = std::move(levels_[0]);
        levels_[0].clear();

        std::vector<SSTable> remaining_l1;
        for (auto& t1 : levels_[1]) {
            bool overlap = false;
            for (const auto& t0 : inputs) {
                if (ranges_overlap(t0, t1)) {
                    overlap = true;
                    break;
                }
            }
            if (overlap) {
                inputs.push_back(std::move(t1));
            } else {
                remaining_l1.push_back(std::move(t1));
            }
        }
        levels_[1] = std::move(remaining_l1);

        std::size_t tomb_dropped = 0;
        std::size_t shad_dropped = 0;
        bool drop_tombs = !has_tables_below(1);
        auto merged = merge_tables(inputs, drop_tombs, tomb_dropped, shad_dropped);

        std::size_t bytes_rewritten = 0;
        int out_tables = 0;
        for (std::size_t i = 0; i < merged.size(); i += cfg_.l1_table_target_keys) {
            std::size_t end = std::min(merged.size(), i + cfg_.l1_table_target_keys);
            std::vector<Entry> chunk(merged.begin() + static_cast<std::ptrdiff_t>(i),
                                     merged.begin() + static_cast<std::ptrdiff_t>(end));
            SSTable sst = build_sstable(1, std::move(chunk));
            bytes_rewritten += sst.size_bytes;
            levels_[1].push_back(std::move(sst));
            ++out_tables;
        }
        std::sort(levels_[1].begin(), levels_[1].end(),
                  [](const SSTable& a, const SSTable& b) { return a.min_key < b.min_key; });

        ++compaction_count_;
        events_.push_back(CompactionEvent{
            compaction_count_, 0, 1, static_cast<int>(inputs.size()), out_tables,
            bytes_rewritten, tomb_dropped, shad_dropped
        });
    }

    std::size_t max_tables = 3;
    for (int lvl = 1; lvl < kMaxLevels - 1; ++lvl) {
        while (levels_[lvl].size() > max_tables) {
            auto victim_it = std::min_element(
                levels_[lvl].begin(), levels_[lvl].end(),
                [](const SSTable& a, const SSTable& b) { return a.created_seq < b.created_seq; });

            std::vector<SSTable> inputs;
            inputs.push_back(std::move(*victim_it));
            levels_[lvl].erase(victim_it);

            std::vector<SSTable> remaining_next;
            for (auto& tn : levels_[lvl + 1]) {
                if (ranges_overlap(inputs[0], tn)) {
                    inputs.push_back(std::move(tn));
                } else {
                    remaining_next.push_back(std::move(tn));
                }
            }
            levels_[lvl + 1] = std::move(remaining_next);

            std::size_t tomb_dropped = 0;
            std::size_t shad_dropped = 0;
            bool drop_tombs = !has_tables_below(lvl + 1);
            auto merged = merge_tables(inputs, drop_tombs, tomb_dropped, shad_dropped);

            std::size_t bytes_rewritten = 0;
            int out_tables = 0;
            std::size_t chunk_keys = cfg_.l1_table_target_keys + static_cast<std::size_t>(lvl) * 8;
            for (std::size_t i = 0; i < merged.size(); i += chunk_keys) {
                std::size_t end = std::min(merged.size(), i + chunk_keys);
                std::vector<Entry> chunk(merged.begin() + static_cast<std::ptrdiff_t>(i),
                                         merged.begin() + static_cast<std::ptrdiff_t>(end));
                SSTable sst = build_sstable(lvl + 1, std::move(chunk));
                bytes_rewritten += sst.size_bytes;
                levels_[lvl + 1].push_back(std::move(sst));
                ++out_tables;
            }
            std::sort(levels_[lvl + 1].begin(), levels_[lvl + 1].end(),
                      [](const SSTable& a, const SSTable& b) { return a.min_key < b.min_key; });

            ++compaction_count_;
            events_.push_back(CompactionEvent{
                compaction_count_, lvl, lvl + 1, static_cast<int>(inputs.size()), out_tables,
                bytes_rewritten, tomb_dropped, shad_dropped
            });
        }
        max_tables *= static_cast<std::size_t>(cfg_.level_multiplier);
    }
}

void LSMEngine::compact_size_tiered() {
    for (int lvl = 0; lvl < kMaxLevels - 1; ++lvl) {
        if (static_cast<int>(levels_[lvl].size()) >= cfg_.tier_trigger) {
            std::vector<SSTable> inputs = std::move(levels_[lvl]);
            levels_[lvl].clear();

            std::size_t tomb_dropped = 0;
            std::size_t shad_dropped = 0;
            bool drop_tombs = levels_[lvl + 1].empty() && !has_tables_below(lvl + 1);
            auto merged = merge_tables(inputs, drop_tombs, tomb_dropped, shad_dropped);

            std::size_t bytes_rewritten = 0;
            int out_tables = 0;
            if (!merged.empty()) {
                SSTable sst = build_sstable(lvl + 1, std::move(merged));
                bytes_rewritten = sst.size_bytes;
                levels_[lvl + 1].push_back(std::move(sst));
                out_tables = 1;
            }

            ++compaction_count_;
            events_.push_back(CompactionEvent{
                compaction_count_, lvl, lvl + 1, static_cast<int>(inputs.size()), out_tables,
                bytes_rewritten, tomb_dropped, shad_dropped
            });
        }
    }
}

LookupTrace LSMEngine::lookup(const std::string& key) const {
    LookupTrace trace;
    trace.key = key;
    trace.strategy = (cfg_.strategy == CompactionStrategy::Leveled) ? "leveled" : "size_tiered";

    auto mit = memtable_.find(key);
    if (mit != memtable_.end()) {
        if (mit->second.is_tombstone) {
            trace.deleted = true;
            trace.steps.push_back(LookupStep{
                "MemTable (RAM)", -1, 0, "", "", "hit_tombstone", false,
                "Found delete tombstone in active MemTable; search stops in RAM."
            });
        } else {
            trace.found = true;
            trace.value = mit->second.value;
            trace.steps.push_back(LookupStep{
                "MemTable (RAM)", -1, 0, "", "", "memtable_hit", false,
                "Found latest value in active MemTable (0 disk reads)."
            });
        }
        return trace;
    }

    trace.steps.push_back(LookupStep{
        "MemTable (RAM)", -1, 0, "", "", "memtable_miss", false,
        "Not in active MemTable; descending to SSTable levels."
    });

    for (int lvl = 0; lvl < kMaxLevels; ++lvl) {
        const auto& tables = levels_[lvl];
        for (int idx = static_cast<int>(tables.size()) - 1; idx >= 0; --idx) {
            const auto& sst = tables[static_cast<std::size_t>(idx)];
            ++trace.total_tables_inspected;
            std::string label = "SST-" + std::to_string(sst.id) + " (L" + std::to_string(lvl) + ")";

            if (sst.entries.empty() || key < sst.min_key || key > sst.max_key) {
                ++trace.range_skips;
                trace.steps.push_back(LookupStep{
                    label, lvl, sst.id, sst.min_key, sst.max_key, "range_skip", false,
                    "Key outside SSTable min/max metadata fence; skipped without disk I/O."
                });
                continue;
            }

            if (sst.bloom.enabled() && !sst.bloom.might_contain(key)) {
                ++trace.bloom_skips;
                trace.steps.push_back(LookupStep{
                    label, lvl, sst.id, sst.min_key, sst.max_key, "bloom_skip", false,
                    "Bloom filter returned negative; avoided 1 disk block read."
                });
                continue;
            }

            ++trace.disk_reads;
            auto it = std::lower_bound(
                sst.entries.begin(), sst.entries.end(), key,
                [](const Entry& e, const std::string& k) { return e.key < k; });

            if (it != sst.entries.end() && it->key == key) {
                if (it->is_tombstone) {
                    trace.deleted = true;
                    trace.steps.push_back(LookupStep{
                        label, lvl, sst.id, sst.min_key, sst.max_key, "hit_tombstone", true,
                        "Disk read hit delete tombstone; older levels are shadowed."
                    });
                } else {
                    trace.found = true;
                    trace.value = it->value;
                    trace.steps.push_back(LookupStep{
                        label, lvl, sst.id, sst.min_key, sst.max_key, "hit_value", true,
                        "Disk read matched key and returned value."
                    });
                }
                return trace;
            } else {
                if (sst.bloom.enabled()) {
                    ++trace.false_positives;
                    trace.steps.push_back(LookupStep{
                        label, lvl, sst.id, sst.min_key, sst.max_key, "bloom_false_positive", true,
                        "Bloom filter false positive caused 1 wasted disk read."
                    });
                } else {
                    trace.steps.push_back(LookupStep{
                        label, lvl, sst.id, sst.min_key, sst.max_key, "bloom_false_positive", true,
                        "Bloom filter disabled; scanned disk block and missed key."
                    });
                }
            }
        }
    }

    return trace;
}

ProbeStats LSMEngine::run_probe_benchmark(const std::vector<std::string>& probe_keys) const {
    ProbeStats ps;
    ps.total_probes = static_cast<int>(probe_keys.size());
    for (const auto& k : probe_keys) {
        auto t = lookup(k);
        if (t.found) {
            ++ps.existing_hits;
        } else {
            ++ps.missing_probes;
        }
        ps.disk_reads += t.disk_reads;
        ps.range_skips += t.range_skips;
        ps.bloom_skips += t.bloom_skips;
        ps.false_positives += t.false_positives;
    }
    if (ps.total_probes > 0) {
        ps.avg_read_amp = static_cast<double>(ps.disk_reads) / static_cast<double>(ps.total_probes);
    }
    int bloom_candidates = ps.bloom_skips + ps.disk_reads;
    if (bloom_candidates > 0) {
        ps.bloom_saved_pct = (100.0 * static_cast<double>(ps.bloom_skips)) /
                             static_cast<double>(bloom_candidates);
    }
    return ps;
}

std::map<std::string, std::string> LSMEngine::materialize_live_state() const {
    std::map<std::string, Entry> latest;
    for (int lvl = kMaxLevels - 1; lvl >= 0; --lvl) {
        for (const auto& sst : levels_[lvl]) {
            for (const auto& e : sst.entries) {
                auto it = latest.find(e.key);
                if (it == latest.end() || e.seq > it->second.seq) {
                    latest[e.key] = e;
                }
            }
        }
    }
    for (const auto& [k, e] : memtable_) {
        auto it = latest.find(k);
        if (it == latest.end() || e.seq > it->second.seq) {
            latest[k] = e;
        }
    }
    std::map<std::string, std::string> live;
    for (const auto& [k, e] : latest) {
        if (!e.is_tombstone) {
            live[k] = e.value;
        }
    }
    return live;
}

EngineMetrics LSMEngine::compute_metrics() const {
    EngineMetrics m;
    m.logical_bytes_written = logical_bytes_written_;
    m.physical_bytes_written = physical_bytes_written_;
    m.flush_count = flush_count_;
    m.compaction_count = compaction_count_;

    std::size_t total_entries = 0;
    for (int lvl = 0; lvl < kMaxLevels; ++lvl) {
        for (const auto& sst : levels_[lvl]) {
            ++m.total_sstables;
            m.total_disk_bytes += sst.size_bytes;
            m.active_tombstones += sst.tombstone_count;
            total_entries += sst.entries.size();
        }
    }

    auto live = materialize_live_state();
    m.live_keys = live.size();
    for (const auto& [k, v] : live) {
        m.live_data_bytes += k.size() + v.size() + 16;
    }

    m.write_amplification = (m.logical_bytes_written > 0)
                                ? static_cast<double>(m.physical_bytes_written) /
                                      static_cast<double>(m.logical_bytes_written)
                                : 1.0;
    m.space_amplification = (m.live_data_bytes > 0)
                                ? static_cast<double>(m.total_disk_bytes) /
                                      static_cast<double>(m.live_data_bytes)
                                : 1.0;
    m.tombstone_ratio_pct = (total_entries > 0)
                                ? (100.0 * static_cast<double>(m.active_tombstones)) /
                                      static_cast<double>(total_entries)
                                : 0.0;
    return m;
}

std::vector<WorkloadPreset> get_workload_presets() {
    return {
        WorkloadPreset{
            "write-heavy-ingest",
            "Write-Heavy Ingest",
            "High-throughput append stream with moderate overwrites across 220 keys.",
            320, 24, 10, 220, 0.20, 0.05, false, 101
        },
        WorkloadPreset{
            "hot-key-overwrite",
            "Hot-Key Overwrite Storm",
            "72% of updates hit a hot 18-key band, stressing space amplification and shadowed versions.",
            380, 22, 10, 140, 0.65, 0.05, true, 202
        },
        WorkloadPreset{
            "tombstone-delete-trap",
            "Bulk Delete Tombstone Trap",
            "Heavy delete ratio (32%) leaves tombstones across L0-L2 until bottom compaction sweeps them.",
            340, 20, 8, 160, 0.20, 0.32, false, 303
        },
        WorkloadPreset{
            "missing-read-flood",
            "Missing-Key Read Flood",
            "85% point lookups target non-existent keys, testing Bloom filter I/O savings.",
            300, 24, 10, 180, 0.25, 0.10, false, 404
        }
    };
}

std::optional<WorkloadPreset> find_preset(const std::string& id) {
    for (const auto& p : get_workload_presets()) {
        if (p.id == id) return p;
    }
    return std::nullopt;
}

SimulationResult run_comparison_simulation(const std::string& preset_id, int operations,
                                           int memtable_limit, int bloom_bpk) {
    auto opt = find_preset(preset_id);
    WorkloadPreset preset = opt.value_or(get_workload_presets().front());

    int safe_ops = std::clamp(operations, 60, 800);
    int safe_mem = std::clamp(memtable_limit, 12, 64);
    int safe_bpk = std::clamp(bloom_bpk, 0, 20);

    auto workload = build_workload(preset, safe_ops);

    EngineConfig leveled_cfg;
    leveled_cfg.strategy = CompactionStrategy::Leveled;
    leveled_cfg.memtable_limit = static_cast<std::size_t>(safe_mem);
    leveled_cfg.bloom_bpk = safe_bpk;

    EngineConfig tiered_cfg = leveled_cfg;
    tiered_cfg.strategy = CompactionStrategy::SizeTiered;

    LSMEngine leveled(leveled_cfg);
    LSMEngine tiered(tiered_cfg);

    for (const auto& [is_del, key, val] : workload.ops) {
        if (is_del) {
            leveled.del(key);
            tiered.del(key);
        } else {
            leveled.put(key, val);
            tiered.put(key, val);
        }
    }

    SimulationResult res;
    res.preset_id = preset.id;
    res.preset_label = preset.label;
    res.operations = safe_ops;
    res.memtable_limit = safe_mem;
    res.bloom_bpk = safe_bpk;
    res.leveled_metrics = leveled.compute_metrics();
    res.tiered_metrics = tiered.compute_metrics();
    res.leveled_probes = leveled.run_probe_benchmark(workload.probe_keys);
    res.tiered_probes = tiered.run_probe_benchmark(workload.probe_keys);
    res.leveled_levels = leveled.levels();
    res.tiered_levels = tiered.levels();
    res.leveled_memtable_size = leveled.memtable().size();
    res.tiered_memtable_size = tiered.memtable().size();
    res.leveled_events = leveled.compaction_events();
    res.tiered_events = tiered.compaction_events();
    res.sample_existing_keys = workload.sample_existing;
    res.sample_deleted_keys = workload.sample_deleted;
    res.sample_missing_keys = workload.sample_missing;

    std::ostringstream note;
    note << std::fixed << std::setprecision(2);
    note << "Size-Tiered cut write amplification to " << res.tiered_metrics.write_amplification
         << "x (vs " << res.leveled_metrics.write_amplification
         << "x Leveled), while Leveled kept space amplification at "
         << res.leveled_metrics.space_amplification << "x (vs "
         << res.tiered_metrics.space_amplification << "x Size-Tiered).";
    res.winner_note = note.str();
    return res;
}

LookupTrace run_lookup_on_preset(const std::string& preset_id, int operations,
                                 int memtable_limit, int bloom_bpk,
                                 const std::string& strategy_name, const std::string& key) {
    auto opt = find_preset(preset_id);
    WorkloadPreset preset = opt.value_or(get_workload_presets().front());

    int safe_ops = std::clamp(operations, 60, 800);
    int safe_mem = std::clamp(memtable_limit, 12, 64);
    int safe_bpk = std::clamp(bloom_bpk, 0, 20);

    auto workload = build_workload(preset, safe_ops);

    EngineConfig cfg;
    cfg.strategy = (strategy_name == "size_tiered")
                       ? CompactionStrategy::SizeTiered
                       : CompactionStrategy::Leveled;
    cfg.memtable_limit = static_cast<std::size_t>(safe_mem);
    cfg.bloom_bpk = safe_bpk;

    LSMEngine engine(cfg);
    for (const auto& [is_del, k, v] : workload.ops) {
        if (is_del) {
            engine.del(k);
        } else {
            engine.put(k, v);
        }
    }
    return engine.lookup(key);
}

} // namespace lsm
