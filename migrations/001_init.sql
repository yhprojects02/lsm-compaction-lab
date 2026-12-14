CREATE SCHEMA IF NOT EXISTS lsm_compaction_lab;

CREATE TABLE IF NOT EXISTS lsm_compaction_lab.experiment_runs (
    id SERIAL PRIMARY KEY,
    preset_id TEXT NOT NULL,
    preset_label TEXT NOT NULL,
    operations INTEGER NOT NULL,
    memtable_limit INTEGER NOT NULL,
    bloom_bpk INTEGER NOT NULL,
    leveled_wa DOUBLE PRECISION NOT NULL,
    tiered_wa DOUBLE PRECISION NOT NULL,
    leveled_sa DOUBLE PRECISION NOT NULL,
    tiered_sa DOUBLE PRECISION NOT NULL,
    leveled_ra DOUBLE PRECISION NOT NULL,
    tiered_ra DOUBLE PRECISION NOT NULL,
    bloom_saved_pct DOUBLE PRECISION NOT NULL,
    summary_json JSONB NOT NULL,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_lsm_runs_created_at
    ON lsm_compaction_lab.experiment_runs (created_at DESC);
