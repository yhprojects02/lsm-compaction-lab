#include "store.hpp"

#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <libpq-fe.h>
#include <sstream>

namespace lsm {

namespace {

std::string now_iso_utc() {
    std::time_t t = std::time(nullptr);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string append_connect_timeout(const std::string& url) {
    if (url.find("connect_timeout=") != std::string::npos) return url;
    char sep = (url.find('?') == std::string::npos) ? '?' : '&';
    return url + sep + "connect_timeout=4";
}

} // namespace

Store::Store() = default;

Store::~Store() {
    if (conn_) {
        PQfinish(static_cast<PGconn*>(conn_));
        conn_ = nullptr;
    }
}

void Store::init(const std::string& database_url, const std::string& migration_path) {
    std::lock_guard<std::mutex> lock(mu_);
    database_url_ = database_url;

    if (!database_url_.empty()) {
        std::string conninfo = append_connect_timeout(database_url_);
        PGconn* pg = PQconnectdb(conninfo.c_str());
        if (pg && PQstatus(pg) == CONNECTION_OK) {
            conn_ = pg;
            std::ifstream ifs(migration_path);
            if (ifs) {
                std::stringstream ss;
                ss << ifs.rdbuf();
                std::string sql = ss.str();
                PGresult* res = PQexec(pg, sql.c_str());
                if (res && (PQresultStatus(res) == PGRES_COMMAND_OK ||
                            PQresultStatus(res) == PGRES_TUPLES_OK)) {
                    use_postgres_ = true;
                    std::cout << "[store] Connected to PostgreSQL schema lsm_compaction_lab\n";
                } else {
                    std::cerr << "[store] Migration warning: "
                              << (res ? PQresultErrorMessage(res) : "null result") << "\n";
                    use_postgres_ = false;
                }
                if (res) PQclear(res);
            } else {
                use_postgres_ = true;
            }
        } else {
            std::cerr << "[store] PostgreSQL unavailable, using in-memory fallback: "
                      << (pg ? PQerrorMessage(pg) : "alloc failed") << "\n";
            if (pg) PQfinish(pg);
            use_postgres_ = false;
        }
    }

    if (!use_postgres_) {
        seed_memory_if_empty_locked();
    }
}

bool Store::ensure_connection_locked() {
    if (!use_postgres_ || !conn_) return false;
    PGconn* pg = static_cast<PGconn*>(conn_);
    if (PQstatus(pg) != CONNECTION_OK) {
        PQreset(pg);
    }
    return PQstatus(pg) == CONNECTION_OK;
}

void Store::seed_memory_if_empty_locked() {
    if (!memory_runs_.empty()) return;
    auto sim = run_comparison_simulation("write-heavy-ingest", 320, 24, 10);
    memory_runs_.push_back(RunRecord{
        next_mem_id_++,
        sim.preset_id,
        sim.preset_label,
        sim.operations,
        sim.memtable_limit,
        sim.bloom_bpk,
        sim.leveled_metrics.write_amplification,
        sim.tiered_metrics.write_amplification,
        sim.leveled_metrics.space_amplification,
        sim.tiered_metrics.space_amplification,
        sim.leveled_probes.avg_read_amp,
        sim.tiered_probes.avg_read_amp,
        sim.leveled_probes.bloom_saved_pct,
        now_iso_utc()
    });
}

std::string Store::storage_mode() const {
    std::lock_guard<std::mutex> lock(mu_);
    return use_postgres_ ? "postgres" : "memory";
}

void Store::save_run(const SimulationResult& sim, const std::string& summary_json) {
    std::lock_guard<std::mutex> lock(mu_);

    if (ensure_connection_locked()) {
        PGconn* pg = static_cast<PGconn*>(conn_);
        std::string s_ops = std::to_string(sim.operations);
        std::string s_mem = std::to_string(sim.memtable_limit);
        std::string s_bpk = std::to_string(sim.bloom_bpk);
        std::string s_lwa = std::to_string(sim.leveled_metrics.write_amplification);
        std::string s_twa = std::to_string(sim.tiered_metrics.write_amplification);
        std::string s_lsa = std::to_string(sim.leveled_metrics.space_amplification);
        std::string s_tsa = std::to_string(sim.tiered_metrics.space_amplification);
        std::string s_lra = std::to_string(sim.leveled_probes.avg_read_amp);
        std::string s_tra = std::to_string(sim.tiered_probes.avg_read_amp);
        std::string s_bsp = std::to_string(sim.leveled_probes.bloom_saved_pct);

        const char* params[13] = {
            sim.preset_id.c_str(),
            sim.preset_label.c_str(),
            s_ops.c_str(),
            s_mem.c_str(),
            s_bpk.c_str(),
            s_lwa.c_str(),
            s_twa.c_str(),
            s_lsa.c_str(),
            s_tsa.c_str(),
            s_lra.c_str(),
            s_tra.c_str(),
            s_bsp.c_str(),
            summary_json.c_str()
        };

        const char* sql =
            "INSERT INTO lsm_compaction_lab.experiment_runs "
            "(preset_id, preset_label, operations, memtable_limit, bloom_bpk, "
            "leveled_wa, tiered_wa, leveled_sa, tiered_sa, leveled_ra, tiered_ra, "
            "bloom_saved_pct, summary_json) "
            "VALUES ($1, $2, $3::int, $4::int, $5::int, $6::double precision, "
            "$7::double precision, $8::double precision, $9::double precision, "
            "$10::double precision, $11::double precision, $12::double precision, $13::jsonb)";

        PGresult* res = PQexecParams(pg, sql, 13, nullptr, params, nullptr, nullptr, 0);
        if (res && PQresultStatus(res) == PGRES_COMMAND_OK) {
            PQclear(res);
            return;
        }
        if (res) {
            std::cerr << "[store] Insert error: " << PQresultErrorMessage(res) << "\n";
            PQclear(res);
        }
    }

    memory_runs_.insert(memory_runs_.begin(), RunRecord{
        next_mem_id_++,
        sim.preset_id,
        sim.preset_label,
        sim.operations,
        sim.memtable_limit,
        sim.bloom_bpk,
        sim.leveled_metrics.write_amplification,
        sim.tiered_metrics.write_amplification,
        sim.leveled_metrics.space_amplification,
        sim.tiered_metrics.space_amplification,
        sim.leveled_probes.avg_read_amp,
        sim.tiered_probes.avg_read_amp,
        sim.leveled_probes.bloom_saved_pct,
        now_iso_utc()
    });
    if (memory_runs_.size() > 30) {
        memory_runs_.resize(30);
    }
}

std::vector<RunRecord> Store::list_recent_runs(int limit) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<RunRecord> out;

    if (ensure_connection_locked()) {
        PGconn* pg = static_cast<PGconn*>(conn_);
        std::string s_limit = std::to_string(std::max(1, std::min(limit, 50)));
        const char* params[1] = {s_limit.c_str()};
        const char* sql =
            "SELECT id, preset_id, preset_label, operations, memtable_limit, bloom_bpk, "
            "leveled_wa, tiered_wa, leveled_sa, tiered_sa, leveled_ra, tiered_ra, "
            "bloom_saved_pct, to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS\"Z\"') "
            "FROM lsm_compaction_lab.experiment_runs "
            "ORDER BY created_at DESC LIMIT $1::int";

        PGresult* res = PQexecParams(pg, sql, 1, nullptr, params, nullptr, nullptr, 0);
        if (res && PQresultStatus(res) == PGRES_TUPLES_OK) {
            int rows = PQntuples(res);
            for (int r = 0; r < rows; ++r) {
                RunRecord rec;
                rec.id = std::stoi(PQgetvalue(res, r, 0));
                rec.preset_id = PQgetvalue(res, r, 1);
                rec.preset_label = PQgetvalue(res, r, 2);
                rec.operations = std::stoi(PQgetvalue(res, r, 3));
                rec.memtable_limit = std::stoi(PQgetvalue(res, r, 4));
                rec.bloom_bpk = std::stoi(PQgetvalue(res, r, 5));
                rec.leveled_wa = std::stod(PQgetvalue(res, r, 6));
                rec.tiered_wa = std::stod(PQgetvalue(res, r, 7));
                rec.leveled_sa = std::stod(PQgetvalue(res, r, 8));
                rec.tiered_sa = std::stod(PQgetvalue(res, r, 9));
                rec.leveled_ra = std::stod(PQgetvalue(res, r, 10));
                rec.tiered_ra = std::stod(PQgetvalue(res, r, 11));
                rec.bloom_saved_pct = std::stod(PQgetvalue(res, r, 12));
                rec.created_at = PQgetvalue(res, r, 13);
                out.push_back(std::move(rec));
            }
            PQclear(res);
            return out;
        }
        if (res) PQclear(res);
    }

    int count = std::min<int>(limit, static_cast<int>(memory_runs_.size()));
    out.assign(memory_runs_.begin(), memory_runs_.begin() + count);
    return out;
}

} // namespace lsm
