# LSM Compaction Lab

Interactive **Modern C++20** storage-engine workbench that runs **Leveled Compaction** (RocksDB / LevelDB style) and **Size-Tiered Compaction** (Cassandra / ScyllaDB style) side-by-side on identical write/overwrite/delete workloads, measuring **Write Amplification (WA)**, **Space Amplification (SA)**, **Read Amplification (RA)**, tombstone accumulation, and **Bloom Filter** disk-I/O savings in real time.

## System Architecture & Dataflow

![LSM Compaction Lab Architecture](docs/images/logic-flow.png)

## Web Workbench Preview

### Desktop Workbench
![Desktop UI](docs/images/ui-desktop.png)

### Mobile Responsive View
<img src="docs/images/ui-mobile.png" alt="Mobile UI" width="360" />

## What It Demonstrates

1. **Dual C++20 LSM-Tree Engines (`src/lsm_engine.cpp`)**:
   - **MemTable (`std::map`)**: Absorbs incoming `PUT` and `DEL` operations in RAM and flushes sorted immutable **SSTables** to Level 0 when capacity is reached.
   - **Leveled Compaction**: Merges overlapping key ranges into non-overlapping level partitions (`L0 -> L1 -> L2 -> L3`), keeping **Space Amplification** and **Read Amplification** low at the cost of higher **Write Amplification**.
   - **Size-Tiered Compaction**: Groups similarly sized SSTables per tier and merges them into one larger table, minimizing disk rewrites (**Write Amplification**) while trading off extra disk footprint and overlapping reads.
   - **Tombstone Safety Invariant**: Delete markers are only purged when no older SSTable exists in the same or lower level, preventing deleted-key resurrection.
2. **Real Bit-Array Bloom Filter (`src/bloom.hpp`)**:
   - Implemented from scratch in C++20 using SplitMix64 + Kirsch-Mitzenmacher double hashing (`h(i) = h1 + i * h2`).
   - Tune `bits_per_key` from `Off (0)` to `16` and watch missing-key disk reads drop by up to **93%+**.
3. **Interactive Point-Lookup Tracer (`POST /api/lookup`)**:
   - Traces any existing, deleted, or missing key from `MemTable -> L0 -> L3`, showing every `Range fence skip`, `Bloom filter skip`, `Bloom false positive`, `Disk hit (value)`, or `Disk hit (tombstone)`.
4. **PostgreSQL Persistence (`src/store.cpp`)**:
   - Auto-applies `migrations/001_init.sql` into isolated schema `lsm_compaction_lab` via `libpq` (`PQexecParams`) with graceful in-memory fallback when `DATABASE_URL` is unreachable.

## Quick Start (Local)

### Prerequisites
- `g++` (GCC 11+ or Clang 14+ with C++20 support)
- `make` and `libpq-dev` (Debian/Ubuntu: `sudo apt-get install g++ make libpq-dev`; macOS: `brew install libpq`)

### Run Tests & Start Server

```bash
cp .env.example .env
# Optional: set DATABASE_URL in .env to persist runs in PostgreSQL

make test
make run
# Open http://localhost:8080
```

### Run via Docker

```bash
docker build -t lsm-compaction-lab .
docker run --rm -p 8080:8080 --env-file .env lsm-compaction-lab
```

## Deployment (GHCR + Dokploy)

Pushing to `main` automatically builds and publishes a `linux/amd64` container image via `.github/workflows/build.yml`:

```text
ghcr.io/yhprojects02/lsm-compaction-lab:latest
```

To deploy on **Dokploy**:
1. Create an Application using Docker image `ghcr.io/yhprojects02/lsm-compaction-lab:latest`.
2. Add `PORT=8080` and `DATABASE_URL=...` under **Environment**.
3. Map your domain (e.g., `lsm-compaction-lab-demo.easyflowtech.com`) to container port `8080`.
4. Verify `GET /api/health` returns `{"status":"ok","storageMode":"postgres","schema":"lsm_compaction_lab","engine":"cpp20-lsm"}`.
