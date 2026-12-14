#include "json_util.hpp"
#include "lsm_engine.hpp"
#include "store.hpp"

#include <arpa/inet.h>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace lsm;

void load_dotenv(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) return;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) val.pop_back();
        if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') ||
                                (val.front() == '\'' && val.back() == '\''))) {
            val = val.substr(1, val.size() - 2);
        }
        if (!key.empty() && std::getenv(key.c_str()) == nullptr) {
            setenv(key.c_str(), val.c_str(), 0);
        }
    }
}

std::string serialize_metrics(const EngineMetrics& m) {
    std::ostringstream o;
    o << "{"
      << "\"logicalBytesWritten\":" << m.logical_bytes_written << ","
      << "\"physicalBytesWritten\":" << m.physical_bytes_written << ","
      << "\"liveDataBytes\":" << m.live_data_bytes << ","
      << "\"totalDiskBytes\":" << m.total_disk_bytes << ","
      << "\"liveKeys\":" << m.live_keys << ","
      << "\"activeTombstones\":" << m.active_tombstones << ","
      << "\"totalSstables\":" << m.total_sstables << ","
      << "\"flushCount\":" << m.flush_count << ","
      << "\"compactionCount\":" << m.compaction_count << ","
      << "\"writeAmplification\":" << json::num(m.write_amplification, 2) << ","
      << "\"spaceAmplification\":" << json::num(m.space_amplification, 2) << ","
      << "\"tombstoneRatioPct\":" << json::num(m.tombstone_ratio_pct, 1)
      << "}";
    return o.str();
}

std::string serialize_probes(const ProbeStats& p) {
    std::ostringstream o;
    o << "{"
      << "\"totalProbes\":" << p.total_probes << ","
      << "\"existingHits\":" << p.existing_hits << ","
      << "\"missingProbes\":" << p.missing_probes << ","
      << "\"diskReads\":" << p.disk_reads << ","
      << "\"rangeSkips\":" << p.range_skips << ","
      << "\"bloomSkips\":" << p.bloom_skips << ","
      << "\"falsePositives\":" << p.false_positives << ","
      << "\"avgReadAmp\":" << json::num(p.avg_read_amp, 2) << ","
      << "\"bloomSavedPct\":" << json::num(p.bloom_saved_pct, 1)
      << "}";
    return o.str();
}

std::string serialize_levels(const std::vector<std::vector<SSTable>>& levels) {
    std::ostringstream o;
    o << "[";
    for (std::size_t lvl = 0; lvl < levels.size(); ++lvl) {
        if (lvl > 0) o << ",";
        o << "{\"level\":" << lvl << ",\"tables\":[";
        for (std::size_t i = 0; i < levels[lvl].size(); ++i) {
            if (i > 0) o << ",";
            const auto& t = levels[lvl][i];
            o << "{"
              << "\"id\":" << t.id << ","
              << "\"level\":" << t.level << ","
              << "\"minKey\":" << json::escape(t.min_key) << ","
              << "\"maxKey\":" << json::escape(t.max_key) << ","
              << "\"entryCount\":" << t.entries.size() << ","
              << "\"liveCount\":" << t.live_count << ","
              << "\"tombstoneCount\":" << t.tombstone_count << ","
              << "\"sizeBytes\":" << t.size_bytes << ","
              << "\"bloomBits\":" << t.bloom.num_bits() << ","
              << "\"bloomHashes\":" << t.bloom.num_hashes() << ","
              << "\"bloomFpRatePct\":" << json::num(t.bloom.theoretical_fp_rate() * 100.0, 2)
              << "}";
        }
        o << "]}";
    }
    o << "]";
    return o.str();
}

std::string serialize_events(const std::vector<CompactionEvent>& events) {
    std::ostringstream o;
    o << "[";
    std::size_t start = (events.size() > 10) ? (events.size() - 10) : 0;
    for (std::size_t i = start; i < events.size(); ++i) {
        if (i > start) o << ",";
        const auto& e = events[i];
        o << "{"
          << "\"step\":" << e.step << ","
          << "\"fromLevel\":" << e.from_level << ","
          << "\"toLevel\":" << e.to_level << ","
          << "\"inputTables\":" << e.input_tables << ","
          << "\"outputTables\":" << e.output_tables << ","
          << "\"bytesRewritten\":" << e.bytes_rewritten << ","
          << "\"tombstonesDropped\":" << e.tombstones_dropped << ","
          << "\"shadowedDropped\":" << e.shadowed_dropped
          << "}";
    }
    o << "]";
    return o.str();
}

std::string serialize_str_array(const std::vector<std::string>& arr) {
    std::ostringstream o;
    o << "[";
    for (std::size_t i = 0; i < arr.size(); ++i) {
        if (i > 0) o << ",";
        o << json::escape(arr[i]);
    }
    o << "]";
    return o.str();
}

std::string serialize_simulation(const SimulationResult& sim) {
    std::ostringstream o;
    o << "{"
      << "\"presetId\":" << json::escape(sim.preset_id) << ","
      << "\"presetLabel\":" << json::escape(sim.preset_label) << ","
      << "\"operations\":" << sim.operations << ","
      << "\"memtableLimit\":" << sim.memtable_limit << ","
      << "\"bloomBpk\":" << sim.bloom_bpk << ","
      << "\"winnerNote\":" << json::escape(sim.winner_note) << ","
      << "\"leveled\":{"
      << "\"metrics\":" << serialize_metrics(sim.leveled_metrics) << ","
      << "\"probes\":" << serialize_probes(sim.leveled_probes) << ","
      << "\"memtableSize\":" << sim.leveled_memtable_size << ","
      << "\"levels\":" << serialize_levels(sim.leveled_levels) << ","
      << "\"events\":" << serialize_events(sim.leveled_events)
      << "},"
      << "\"sizeTiered\":{"
      << "\"metrics\":" << serialize_metrics(sim.tiered_metrics) << ","
      << "\"probes\":" << serialize_probes(sim.tiered_probes) << ","
      << "\"memtableSize\":" << sim.tiered_memtable_size << ","
      << "\"levels\":" << serialize_levels(sim.tiered_levels) << ","
      << "\"events\":" << serialize_events(sim.tiered_events)
      << "},"
      << "\"sampleKeys\":{"
      << "\"existing\":" << serialize_str_array(sim.sample_existing_keys) << ","
      << "\"deleted\":" << serialize_str_array(sim.sample_deleted_keys) << ","
      << "\"missing\":" << serialize_str_array(sim.sample_missing_keys)
      << "}"
      << "}";
    return o.str();
}

std::string serialize_lookup(const LookupTrace& tr) {
    std::ostringstream o;
    o << "{"
      << "\"key\":" << json::escape(tr.key) << ","
      << "\"strategy\":" << json::escape(tr.strategy) << ","
      << "\"found\":" << (tr.found ? "true" : "false") << ","
      << "\"deleted\":" << (tr.deleted ? "true" : "false") << ","
      << "\"value\":" << json::escape(tr.value) << ","
      << "\"totalTablesInspected\":" << tr.total_tables_inspected << ","
      << "\"diskReads\":" << tr.disk_reads << ","
      << "\"rangeSkips\":" << tr.range_skips << ","
      << "\"bloomSkips\":" << tr.bloom_skips << ","
      << "\"falsePositives\":" << tr.false_positives << ","
      << "\"steps\":[";
    for (std::size_t i = 0; i < tr.steps.size(); ++i) {
        if (i > 0) o << ",";
        const auto& s = tr.steps[i];
        o << "{"
          << "\"target\":" << json::escape(s.target) << ","
          << "\"level\":" << s.level << ","
          << "\"tableId\":" << s.table_id << ","
          << "\"minKey\":" << json::escape(s.min_key) << ","
          << "\"maxKey\":" << json::escape(s.max_key) << ","
          << "\"verdict\":" << json::escape(s.verdict) << ","
          << "\"diskIo\":" << (s.disk_io ? "true" : "false") << ","
          << "\"detail\":" << json::escape(s.detail)
          << "}";
    }
    o << "]}";
    return o.str();
}

std::string content_type_for(const std::string& path) {
    if (path.ends_with(".html")) return "text/html; charset=utf-8";
    if (path.ends_with(".css")) return "text/css; charset=utf-8";
    if (path.ends_with(".js")) return "application/javascript; charset=utf-8";
    if (path.ends_with(".svg")) return "image/svg+xml";
    if (path.ends_with(".png")) return "image/png";
    if (path.ends_with(".json")) return "application/json; charset=utf-8";
    return "application/octet-stream";
}

bool read_file_bytes(const std::string& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

void send_response(int fd, int status, const std::string& status_text,
                   const std::string& content_type, const std::string& body) {
    std::ostringstream resp;
    resp << "HTTP/1.1 " << status << " " << status_text << "\r\n"
         << "Content-Type: " << content_type << "\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Cache-Control: no-cache\r\n"
         << "Connection: close\r\n\r\n"
         << body;
    std::string raw = resp.str();
    std::size_t sent = 0;
    while (sent < raw.size()) {
        ssize_t n = send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<std::size_t>(n);
    }
}

void handle_client(int fd, Store* store) {
    struct timeval tv{};
    tv.tv_sec = 5;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::string req;
    char buf[4096];
    std::size_t header_end = std::string::npos;
    std::size_t content_length = 0;

    while (req.size() < 262144) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        if (header_end == std::string::npos) {
            header_end = req.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                std::string headers = req.substr(0, header_end);
                std::string lower = headers;
                for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                auto cl_pos = lower.find("content-length:");
                if (cl_pos != std::string::npos) {
                    auto line_end = lower.find("\r\n", cl_pos);
                    std::string val = lower.substr(cl_pos + 15, line_end - (cl_pos + 15));
                    try { content_length = static_cast<std::size_t>(std::stoul(val)); } catch (...) {}
                }
            }
        }
        if (header_end != std::string::npos && req.size() >= header_end + 4 + content_length) {
            break;
        }
    }

    if (req.empty()) {
        close(fd);
        return;
    }

    std::istringstream line_ss(req.substr(0, req.find("\r\n")));
    std::string method, target;
    line_ss >> method >> target;
    auto qpos = target.find('?');
    std::string path = (qpos == std::string::npos) ? target : target.substr(0, qpos);
    std::string body = (header_end != std::string::npos) ? req.substr(header_end + 4) : "";

    if (method == "GET" && path == "/api/health") {
        std::ostringstream o;
        o << "{"
          << "\"status\":\"ok\","
          << "\"storageMode\":" << json::escape(store->storage_mode()) << ","
          << "\"schema\":" << json::escape(store->schema_name()) << ","
          << "\"engine\":\"cpp20-lsm\""
          << "}";
        send_response(fd, 200, "OK", "application/json; charset=utf-8", o.str());
    } else if (method == "GET" && path == "/api/presets") {
        auto presets = get_workload_presets();
        std::ostringstream o;
        o << "{\"presets\":[";
        for (std::size_t i = 0; i < presets.size(); ++i) {
            if (i > 0) o << ",";
            const auto& p = presets[i];
            o << "{"
              << "\"id\":" << json::escape(p.id) << ","
              << "\"label\":" << json::escape(p.label) << ","
              << "\"summary\":" << json::escape(p.summary) << ","
              << "\"defaultOps\":" << p.default_ops << ","
              << "\"defaultMemtable\":" << p.default_memtable << ","
              << "\"defaultBpk\":" << p.default_bpk
              << "}";
        }
        o << "]}";
        send_response(fd, 200, "OK", "application/json; charset=utf-8", o.str());
    } else if (method == "POST" && path == "/api/simulate") {
        std::string preset_id = json::extract_string(body, "presetId").value_or("write-heavy-ingest");
        int ops = json::extract_int(body, "operations").value_or(320);
        int mem = json::extract_int(body, "memtableLimit").value_or(24);
        int bpk = json::extract_int(body, "bloomBpk").value_or(10);

        auto sim = run_comparison_simulation(preset_id, ops, mem, bpk);
        std::ostringstream summary;
        summary << "{\"winnerNote\":" << json::escape(sim.winner_note)
                << ",\"leveledTables\":" << sim.leveled_metrics.total_sstables
                << ",\"tieredTables\":" << sim.tiered_metrics.total_sstables << "}";
        store->save_run(sim, summary.str());

        send_response(fd, 200, "OK", "application/json; charset=utf-8", serialize_simulation(sim));
    } else if (method == "POST" && path == "/api/lookup") {
        std::string preset_id = json::extract_string(body, "presetId").value_or("write-heavy-ingest");
        int ops = json::extract_int(body, "operations").value_or(320);
        int mem = json::extract_int(body, "memtableLimit").value_or(24);
        int bpk = json::extract_int(body, "bloomBpk").value_or(10);
        std::string strategy = json::extract_string(body, "strategy").value_or("leveled");
        std::string key = json::extract_string(body, "key").value_or("order:0001");

        auto trace = run_lookup_on_preset(preset_id, ops, mem, bpk, strategy, key);
        send_response(fd, 200, "OK", "application/json; charset=utf-8", serialize_lookup(trace));
    } else if (method == "GET" && path == "/api/history") {
        auto runs = store->list_recent_runs(12);
        std::ostringstream o;
        o << "{\"storageMode\":" << json::escape(store->storage_mode()) << ",\"runs\":[";
        for (std::size_t i = 0; i < runs.size(); ++i) {
            if (i > 0) o << ",";
            const auto& r = runs[i];
            o << "{"
              << "\"id\":" << r.id << ","
              << "\"presetId\":" << json::escape(r.preset_id) << ","
              << "\"presetLabel\":" << json::escape(r.preset_label) << ","
              << "\"operations\":" << r.operations << ","
              << "\"memtableLimit\":" << r.memtable_limit << ","
              << "\"bloomBpk\":" << r.bloom_bpk << ","
              << "\"leveledWa\":" << json::num(r.leveled_wa, 2) << ","
              << "\"tieredWa\":" << json::num(r.tiered_wa, 2) << ","
              << "\"leveledSa\":" << json::num(r.leveled_sa, 2) << ","
              << "\"tieredSa\":" << json::num(r.tiered_sa, 2) << ","
              << "\"leveledRa\":" << json::num(r.leveled_ra, 2) << ","
              << "\"tieredRa\":" << json::num(r.tiered_ra, 2) << ","
              << "\"bloomSavedPct\":" << json::num(r.bloom_saved_pct, 1) << ","
              << "\"createdAt\":" << json::escape(r.created_at)
              << "}";
        }
        o << "]}";
        send_response(fd, 200, "OK", "application/json; charset=utf-8", o.str());
    } else if (method == "GET") {
        std::string rel = (path == "/" || path.empty()) ? "/index.html" : path;
        if (rel.find("..") != std::string::npos) {
            send_response(fd, 403, "Forbidden", "text/plain", "Forbidden");
        } else {
            std::string file_data;
            if (read_file_bytes("static" + rel, file_data)) {
                send_response(fd, 200, "OK", content_type_for(rel), file_data);
            } else {
                send_response(fd, 404, "Not Found", "application/json", "{\"error\":\"Not found\"}");
            }
        }
    } else {
        send_response(fd, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed\"}");
    }

    close(fd);
}

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    load_dotenv(".env");

    int port = 8080;
    if (const char* env_port = std::getenv("PORT")) {
        try { port = std::stoi(env_port); } catch (...) {}
    }

    std::string db_url;
    if (const char* env_db = std::getenv("DATABASE_URL")) {
        db_url = env_db;
    }

    Store store;
    store.init(db_url, "migrations/001_init.sql");

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        std::cerr << "Failed to create socket\n";
        return 1;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(port));

    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Failed to bind port " << port << "\n";
        close(server_fd);
        return 1;
    }

    if (listen(server_fd, 64) < 0) {
        std::cerr << "Failed to listen\n";
        close(server_fd);
        return 1;
    }

    std::cout << "LSM Compaction Lab listening on http://0.0.0.0:" << port
              << " (storage=" << store.storage_mode() << ")\n" << std::flush;

    while (true) {
        sockaddr_in client{};
        socklen_t len = sizeof(client);
        int cfd = accept(server_fd, reinterpret_cast<sockaddr*>(&client), &len);
        if (cfd < 0) continue;
        std::thread(handle_client, cfd, &store).detach();
    }

    close(server_fd);
    return 0;
}
