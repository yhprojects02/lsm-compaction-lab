const state = {
  presets: [],
  currentSim: null,
  viewStrategy: "leveled",
};

const els = {
  runtimeStatus: document.getElementById("runtimeStatus"),
  presetSelect: document.getElementById("presetSelect"),
  presetSummary: document.getElementById("presetSummary"),
  opsRange: document.getElementById("opsRange"),
  opsValue: document.getElementById("opsValue"),
  memRange: document.getElementById("memRange"),
  memValue: document.getElementById("memValue"),
  simForm: document.getElementById("simForm"),
  runBtn: document.getElementById("runBtn"),
  winnerNote: document.getElementById("winnerNote"),
  metricsBody: document.getElementById("metricsBody"),
  topologyCanvas: document.getElementById("topologyCanvas"),
  compactionLogBody: document.getElementById("compactionLogBody"),
  traceForm: document.getElementById("traceForm"),
  traceKeyInput: document.getElementById("traceKeyInput"),
  traceStrategySelect: document.getElementById("traceStrategySelect"),
  sampleKeysRow: document.getElementById("sampleKeysRow"),
  traceSummary: document.getElementById("traceSummary"),
  traceBody: document.getElementById("traceBody"),
  historyBody: document.getElementById("historyBody"),
};

function getSelectedBpk() {
  const checked = document.querySelector('input[name="bpk"]:checked');
  return checked ? Number(checked.value) : 10;
}

function setSelectedBpk(val) {
  const target = document.querySelector(`input[name="bpk"][value="${val}"]`);
  if (target) target.checked = true;
}

function escapeHtml(str) {
  return String(str)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

function formatBytes(bytes) {
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${bytes} B`;
}

async function fetchHealth() {
  try {
    const res = await fetch("/api/health");
    const data = await res.json();
    const modeLabel = data.storageMode === "postgres" ? "PostgreSQL" : "Memory";
    els.runtimeStatus.textContent = `C++20 / ${modeLabel}`;
  } catch {
    els.runtimeStatus.textContent = "C++20 / Offline";
  }
}

async function loadPresets() {
  const res = await fetch("/api/presets");
  const data = await res.json();
  state.presets = data.presets || [];
  els.presetSelect.innerHTML = state.presets
    .map((p) => `<option value="${escapeHtml(p.id)}">${escapeHtml(p.label)}</option>`)
    .join("");
  if (state.presets.length > 0) {
    applyPresetDefaults(state.presets[0].id);
  }
}

function applyPresetDefaults(presetId) {
  const preset = state.presets.find((p) => p.id === presetId);
  if (!preset) return;
  els.presetSummary.textContent = preset.summary;
  els.opsRange.value = preset.defaultOps;
  els.opsValue.textContent = String(preset.defaultOps);
  els.memRange.value = preset.defaultMemtable;
  els.memValue.textContent = String(preset.defaultMemtable);
  setSelectedBpk(preset.defaultBpk);
}

function renderScoreboard(sim) {
  els.winnerNote.textContent = sim.winnerNote;
  const lm = sim.leveled.metrics;
  const tm = sim.sizeTiered.metrics;
  const lp = sim.leveled.probes;
  const tp = sim.sizeTiered.probes;

  const rows = [
    {
      label: "Write amplification (WA)",
      l: `${lm.writeAmplification.toFixed(2)}x`,
      t: `${tm.writeAmplification.toFixed(2)}x`,
      lClass: lm.writeAmplification <= tm.writeAmplification ? "val-good" : "val-warn",
      tClass: tm.writeAmplification <= lm.writeAmplification ? "val-good" : "val-warn",
      note: `Physical disk written: ${formatBytes(lm.physicalBytesWritten)} vs ${formatBytes(tm.physicalBytesWritten)}`,
    },
    {
      label: "Space amplification (SA)",
      l: `${lm.spaceAmplification.toFixed(2)}x`,
      t: `${tm.spaceAmplification.toFixed(2)}x`,
      lClass: lm.spaceAmplification <= tm.spaceAmplification ? "val-good" : "val-warn",
      tClass: tm.spaceAmplification <= lm.spaceAmplification ? "val-good" : "val-warn",
      note: `Disk footprint: ${formatBytes(lm.totalDiskBytes)} vs ${formatBytes(tm.totalDiskBytes)} for ${lm.liveKeys} live keys`,
    },
    {
      label: "Read amplification (avg disk I/O)",
      l: `${lp.avgReadAmp.toFixed(2)} / query`,
      t: `${tp.avgReadAmp.toFixed(2)} / query`,
      lClass: lp.avgReadAmp <= tp.avgReadAmp ? "val-good" : "val-warn",
      tClass: tp.avgReadAmp <= lp.avgReadAmp ? "val-good" : "val-warn",
      note: `Across ${lp.totalProbes} mixed point lookups (${lp.diskReads} vs ${tp.diskReads} total SSTable reads)`,
    },
    {
      label: "Bloom filter I/O saved",
      l: `${lp.bloomSavedPct.toFixed(1)}%`,
      t: `${tp.bloomSavedPct.toFixed(1)}%`,
      lClass: lp.bloomSavedPct >= 50 ? "val-accent" : "val-warn",
      tClass: tp.bloomSavedPct >= 50 ? "val-accent" : "val-warn",
      note: `Skipped ${lp.bloomSkips} (Leveled) and ${tp.bloomSkips} (Tiered) disk reads at ${sim.bloomBpk} bits/key`,
    },
    {
      label: "Compactions / SSTables / Tombstones",
      l: `${lm.compactionCount} merges / ${lm.totalSstables} tables / ${lm.tombstoneRatioPct.toFixed(1)}%`,
      t: `${tm.compactionCount} merges / ${tm.totalSstables} tables / ${tm.tombstoneRatioPct.toFixed(1)}%`,
      lClass: "",
      tClass: "",
      note: `Active tombstones waiting for bottom compaction: ${lm.activeTombstones} vs ${tm.activeTombstones}`,
    },
  ];

  els.metricsBody.innerHTML = rows
    .map(
      (r) => `
      <tr>
        <td>${escapeHtml(r.label)}</td>
        <td class="num ${r.lClass}">${escapeHtml(r.l)}</td>
        <td class="num ${r.tClass}">${escapeHtml(r.t)}</td>
        <td>${escapeHtml(r.note)}</td>
      </tr>`
    )
    .join("");
}

function renderTopology(sim) {
  const view = state.viewStrategy === "size_tiered" ? sim.sizeTiered : sim.leveled;
  const rows = [];

  rows.push(`
    <div class="level-row">
      <div class="level-meta">
        <span class="level-name">MemTable</span>
        <span class="level-count">${view.memtableSize} / ${sim.memtableLimit} keys</span>
      </div>
      <div class="level-track">
        <div class="sst-block memtable-block">
          <div class="sst-head"><span>Active RAM buffer</span><span>0 disk I/O</span></div>
          <div class="sst-range">Flushes to L0 when full</div>
        </div>
      </div>
    </div>
  `);

  for (const lvl of view.levels) {
    const tablesHtml =
      lvl.tables.length === 0
        ? `<span class="level-empty">No SSTables at Level ${lvl.level}</span>`
        : lvl.tables
            .map((t) => {
              const total = Math.max(1, t.liveCount + t.tombstoneCount);
              const livePct = Math.round((t.liveCount / total) * 100);
              const tombPct = 100 - livePct;
              return `
                <div class="sst-block">
                  <div class="sst-head">
                    <span>SST-${t.id}</span>
                    <span>${t.liveCount}L / ${t.tombstoneCount}T</span>
                  </div>
                  <div class="sst-range">${escapeHtml(t.minKey)} .. ${escapeHtml(t.maxKey)}</div>
                  <div class="sst-bar" title="Live vs Tombstone ratio">
                    <div class="sst-bar-live" style="width:${livePct}%"></div>
                    <div class="sst-bar-tomb" style="width:${tombPct}%"></div>
                  </div>
                </div>
              `;
            })
            .join("");

    rows.push(`
      <div class="level-row">
        <div class="level-meta">
          <span class="level-name">Level ${lvl.level}</span>
          <span class="level-count">${lvl.tables.length} SSTables</span>
        </div>
        <div class="level-track">${tablesHtml}</div>
      </div>
    `);
  }

  els.topologyCanvas.innerHTML = rows.join("");

  if (!view.events || view.events.length === 0) {
    els.compactionLogBody.innerHTML =
      `<tr><td colspan="6">No compaction merges triggered for this operation count.</td></tr>`;
  } else {
    els.compactionLogBody.innerHTML = view.events
      .map(
        (ev) => `
        <tr>
          <td class="num">#${ev.step}</td>
          <td class="num">L${ev.fromLevel} -> L${ev.toLevel}</td>
          <td class="num">${ev.inputTables} -> ${ev.outputTables}</td>
          <td class="num">${formatBytes(ev.bytesRewritten)}</td>
          <td class="num">${ev.shadowedDropped}</td>
          <td class="num">${ev.tombstonesDropped}</td>
        </tr>`
      )
      .join("");
  }
}

function renderSampleKeys(sim) {
  const groups = [
    { label: "Existing:", keys: sim.sampleKeys.existing || [] },
    { label: "Deleted:", keys: sim.sampleKeys.deleted || [] },
    { label: "Missing:", keys: sim.sampleKeys.missing || [] },
  ];
  els.sampleKeysRow.innerHTML = groups
    .filter((g) => g.keys.length > 0)
    .map(
      (g) =>
        `<span>${escapeHtml(g.label)} ${g.keys
          .map(
            (k) =>
              `<button type="button" class="sample-link" data-key="${escapeHtml(k)}">${escapeHtml(k)}</button>`
          )
          .join(", ")}</span>`
    )
    .join("");
}

async function runTrace(overrideKey) {
  const key = (overrideKey || els.traceKeyInput.value || "order:0001").trim();
  els.traceKeyInput.value = key;
  const payload = {
    presetId: els.presetSelect.value,
    operations: Number(els.opsRange.value),
    memtableLimit: Number(els.memRange.value),
    bloomBpk: getSelectedBpk(),
    strategy: els.traceStrategySelect.value,
    key,
  };

  const res = await fetch("/api/lookup", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload),
  });
  const tr = await res.json();

  const statusText = tr.found
    ? `Found value (${tr.value})`
    : tr.deleted
      ? "Deleted (shadowed by tombstone)"
      : "Not found (missing key)";

  els.traceSummary.innerHTML = `
    <span><strong>Result:</strong> ${escapeHtml(statusText)}</span>
    <span><strong>Disk reads:</strong> <span class="num">${tr.diskReads}</span></span>
    <span><strong>Bloom skips:</strong> <span class="num val-good">${tr.bloomSkips}</span></span>
    <span><strong>Range skips:</strong> <span class="num">${tr.rangeSkips}</span></span>
    <span><strong>False positives:</strong> <span class="num ${tr.falsePositives > 0 ? "val-warn" : ""}">${tr.falsePositives}</span></span>
  `;

  const verdictLabel = {
    memtable_hit: ["MemTable hit", "verdict-hit"],
    memtable_miss: ["MemTable miss", ""],
    range_skip: ["Range fence skip", "verdict-skip"],
    bloom_skip: ["Bloom filter skip", "verdict-skip"],
    bloom_false_positive: ["Bloom false positive", "verdict-fp"],
    hit_value: ["Disk hit (value)", "verdict-hit"],
    hit_tombstone: ["Disk hit (tombstone)", "verdict-fp"],
  };

  els.traceBody.innerHTML = tr.steps
    .map((s) => {
      const [label, cls] = verdictLabel[s.verdict] || [s.verdict, ""];
      const fence = s.minKey ? `${s.minKey} .. ${s.maxKey}` : "RAM";
      return `
        <tr>
          <td class="num">${escapeHtml(s.target)}</td>
          <td class="num">${escapeHtml(fence)}</td>
          <td class="verdict-cell ${cls}">${escapeHtml(label)}</td>
          <td class="num">${s.diskIo ? "1 read" : "0"}</td>
          <td>${escapeHtml(s.detail)}</td>
        </tr>`;
    })
    .join("");
}

async function loadHistory() {
  const res = await fetch("/api/history");
  const data = await res.json();
  const runs = data.runs || [];
  if (runs.length === 0) {
    els.historyBody.innerHTML = `<tr><td colspan="6">No runs recorded yet.</td></tr>`;
    return;
  }
  els.historyBody.innerHTML = runs
    .map(
      (r) => `
      <tr>
        <td class="num">#${r.id}</td>
        <td>${escapeHtml(r.presetLabel)}</td>
        <td class="num">${r.operations} / ${r.memtableLimit} / ${r.bloomBpk} bpk</td>
        <td class="num">${r.leveledWa.toFixed(2)}x / ${r.leveledSa.toFixed(2)}x / ${r.leveledRa.toFixed(2)}</td>
        <td class="num">${r.tieredWa.toFixed(2)}x / ${r.tieredSa.toFixed(2)}x / ${r.tieredRa.toFixed(2)}</td>
        <td class="num val-good">${r.bloomSavedPct.toFixed(1)}%</td>
      </tr>`
    )
    .join("");
}

async function runSimulation() {
  els.runBtn.disabled = true;
  els.runBtn.textContent = "Running...";
  try {
    const payload = {
      presetId: els.presetSelect.value,
      operations: Number(els.opsRange.value),
      memtableLimit: Number(els.memRange.value),
      bloomBpk: getSelectedBpk(),
    };
    const res = await fetch("/api/simulate", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    });
    const sim = await res.json();
    state.currentSim = sim;
    renderScoreboard(sim);
    renderTopology(sim);
    renderSampleKeys(sim);

    const defaultKey =
      (sim.sampleKeys.missing && sim.sampleKeys.missing[0]) ||
      (sim.sampleKeys.existing && sim.sampleKeys.existing[0]) ||
      "order:0001";
    await Promise.all([runTrace(defaultKey), loadHistory()]);
  } finally {
    els.runBtn.disabled = false;
    els.runBtn.textContent = "Run workload";
  }
}

els.presetSelect.addEventListener("change", (e) => {
  applyPresetDefaults(e.target.value);
  runSimulation();
});

els.opsRange.addEventListener("input", (e) => {
  els.opsValue.textContent = e.target.value;
});

els.memRange.addEventListener("input", (e) => {
  els.memValue.textContent = e.target.value;
});

els.simForm.addEventListener("submit", (e) => {
  e.preventDefault();
  runSimulation();
});

document.querySelectorAll('input[name="viewStrategy"]').forEach((radio) => {
  radio.addEventListener("change", (e) => {
    state.viewStrategy = e.target.value;
    els.traceStrategySelect.value = state.viewStrategy;
    if (state.currentSim) {
      renderTopology(state.currentSim);
      runTrace();
    }
  });
});

els.traceForm.addEventListener("submit", (e) => {
  e.preventDefault();
  runTrace();
});

els.sampleKeysRow.addEventListener("click", (e) => {
  const btn = e.target.closest(".sample-link");
  if (!btn) return;
  runTrace(btn.dataset.key);
});

async function bootstrap() {
  await fetchHealth();
  await loadPresets();
  await runSimulation();
}

bootstrap();
