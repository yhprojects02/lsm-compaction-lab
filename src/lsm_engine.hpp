#pragma once

#include "bloom.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace lsm {

enum class CompactionStrategy {
    Leveled,
    SizeTiered
};

struct Entry {
    std::string key;
    std::string value;
    std::uint64_t seq = 0;
    bool is_tombstone = false;

    std::size_t byte_size() const {
        return key.size() + value.size() + 16;
    }
};

struct SSTable {
    int id = 0;
    int level = 0;
    std::string min_key;
    std::string max_key;
    std::vector<Entry> entries;
    std::size_t live_count = 0;
    std::size_t tombstone_count = 0;
    std::size_t size_bytes = 0;
    std::uint64_t created_seq = 0;
    BloomFilter bloom;
};

struct CompactionEvent {
    int step = 0;
    int from_level = 0;
    int to_level = 0;
    int input_tables = 0;
    int output_tables = 0;
    std::size_t bytes_rewritten = 0;
    std::size_t tombstones_dropped = 0;
    std::size_t shadowed_dropped = 0;
};

struct LookupStep {
    std::string target;
    int level = -1;
    int table_id = 0;
    std::string min_key;
    std::string max_key;
    std::string verdict;
    bool disk_io = false;
    std::string detail;
};

struct LookupTrace {
    std::string key;
    std::string strategy;
    bool found = false;
    bool deleted = false;
    std::string value;
    int total_tables_inspected = 0;
    int disk_reads = 0;
    int range_skips = 0;
    int bloom_skips = 0;
    int false_positives = 0;
    std::vector<LookupStep> steps;
};

struct ProbeStats {
    int total_probes = 0;
    int existing_hits = 0;
    int missing_probes = 0;
    int disk_reads = 0;
    int range_skips = 0;
    int bloom_skips = 0;
    int false_positives = 0;
    double avg_read_amp = 0.0;
    double bloom_saved_pct = 0.0;
};

struct EngineConfig {
    CompactionStrategy strategy = CompactionStrategy::Leveled;
    std::size_t memtable_limit = 24;
    int l0_trigger = 4;
    int level_multiplier = 3;
    std::size_t l1_table_target_keys = 28;
    int tier_trigger = 4;
    int bloom_bpk = 10;
};

struct EngineMetrics {
    std::size_t logical_bytes_written = 0;
    std::size_t physical_bytes_written = 0;
    std::size_t live_data_bytes = 0;
    std::size_t total_disk_bytes = 0;
    std::size_t live_keys = 0;
    std::size_t active_tombstones = 0;
    int total_sstables = 0;
    int flush_count = 0;
    int compaction_count = 0;
    double write_amplification = 1.0;
    double space_amplification = 1.0;
    double tombstone_ratio_pct = 0.0;
};

struct WorkloadPreset {
    std::string id;
    std::string label;
    std::string summary;
    int default_ops = 280;
    int default_memtable = 24;
    int default_bpk = 10;
    int keyspace = 180;
    double update_ratio = 0.25;
    double delete_ratio = 0.10;
    bool zipf_hot_keys = false;
    std::uint64_t seed = 42;
};

struct SimulationResult {
    std::string preset_id;
    std::string preset_label;
    int operations = 0;
    int memtable_limit = 24;
    int bloom_bpk = 10;
    EngineMetrics leveled_metrics;
    EngineMetrics tiered_metrics;
    ProbeStats leveled_probes;
    ProbeStats tiered_probes;
    std::vector<std::vector<SSTable>> leveled_levels;
    std::vector<std::vector<SSTable>> tiered_levels;
    std::size_t leveled_memtable_size = 0;
    std::size_t tiered_memtable_size = 0;
    std::vector<CompactionEvent> leveled_events;
    std::vector<CompactionEvent> tiered_events;
    std::vector<std::string> sample_existing_keys;
    std::vector<std::string> sample_deleted_keys;
    std::vector<std::string> sample_missing_keys;
    std::string winner_note;
};

class LSMEngine {
public:
    static constexpr int kMaxLevels = 4;

    explicit LSMEngine(EngineConfig cfg);

    void put(const std::string& key, const std::string& value);
    void del(const std::string& key);
    void flush_memtable();
    LookupTrace lookup(const std::string& key) const;
    ProbeStats run_probe_benchmark(const std::vector<std::string>& probe_keys) const;
    EngineMetrics compute_metrics() const;

    const std::vector<std::vector<SSTable>>& levels() const { return levels_; }
    const std::map<std::string, Entry>& memtable() const { return memtable_; }
    const std::vector<CompactionEvent>& compaction_events() const { return events_; }
    const EngineConfig& config() const { return cfg_; }

    std::map<std::string, std::string> materialize_live_state() const;

private:
    SSTable build_sstable(int level, std::vector<Entry> entries);
    void maybe_compact();
    void compact_leveled();
    void compact_size_tiered();
    std::vector<Entry> merge_tables(const std::vector<SSTable>& tables, bool drop_tombstones,
                                    std::size_t& tombstones_dropped, std::size_t& shadowed_dropped);
    static bool ranges_overlap(const SSTable& a, const SSTable& b);
    bool has_tables_below(int level) const;

    EngineConfig cfg_;
    std::uint64_t seq_ = 0;
    int next_table_id_ = 1;
    std::map<std::string, Entry> memtable_;
    std::vector<std::vector<SSTable>> levels_;
    std::vector<CompactionEvent> events_;

    std::size_t logical_bytes_written_ = 0;
    std::size_t physical_bytes_written_ = 0;
    int flush_count_ = 0;
    int compaction_count_ = 0;
};

std::vector<WorkloadPreset> get_workload_presets();
std::optional<WorkloadPreset> find_preset(const std::string& id);
SimulationResult run_comparison_simulation(const std::string& preset_id, int operations,
                                           int memtable_limit, int bloom_bpk);
LookupTrace run_lookup_on_preset(const std::string& preset_id, int operations,
                                 int memtable_limit, int bloom_bpk,
                                 const std::string& strategy_name, const std::string& key);

} // namespace lsm
