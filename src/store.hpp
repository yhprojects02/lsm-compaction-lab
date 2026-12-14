#pragma once

#include "lsm_engine.hpp"

#include <mutex>
#include <string>
#include <vector>

namespace lsm {

struct RunRecord {
    int id = 0;
    std::string preset_id;
    std::string preset_label;
    int operations = 0;
    int memtable_limit = 0;
    int bloom_bpk = 0;
    double leveled_wa = 0.0;
    double tiered_wa = 0.0;
    double leveled_sa = 0.0;
    double tiered_sa = 0.0;
    double leveled_ra = 0.0;
    double tiered_ra = 0.0;
    double bloom_saved_pct = 0.0;
    std::string created_at;
};

class Store {
public:
    Store();
    ~Store();

    void init(const std::string& database_url, const std::string& migration_path);
    std::string storage_mode() const;
    std::string schema_name() const { return "lsm_compaction_lab"; }

    void save_run(const SimulationResult& sim, const std::string& summary_json);
    std::vector<RunRecord> list_recent_runs(int limit = 12);

private:
    bool ensure_connection_locked();
    void seed_memory_if_empty_locked();

    mutable std::mutex mu_;
    std::string database_url_;
    bool use_postgres_ = false;
    void* conn_ = nullptr;
    std::vector<RunRecord> memory_runs_;
    int next_mem_id_ = 1;
};

} // namespace lsm
