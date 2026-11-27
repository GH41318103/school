import { EdgeWarRoomClient } from "./ws_client.js";
import { SpcChartController } from "./spc_chart.js";
import { WaferMapController } from "./wafer_map.js";

const MAX_SPC_POINTS = 50;

const METRIC_META = {
  temp:  { label: "腔體溫度 (°C)", unit: "°C", field: "temp", targetField: "target_temp", minSigma: 0.35 },
  press: { label: "腔體壓力 (mTorr)", unit: "mTorr", field: "press", targetField: "target_press", minSigma: 1.2 },
  rf:    { label: "射頻功率 (W)", unit: "W", field: "rf", targetField: "target_rf", minSigma: 4.5 }
};

class WarRoomApp {
  constructor() {
    this.selectedToolIdx = 0;
    this.selectedMetric = "temp";
    this.toolHistories = Array.from({ length: 10 }, () => []);
    this.latestTools = [];
    this.lastSeenAlarmId = 0;
    this.activeSnapshot = null;
    this.lastWaferFetchMs = 0;

    this.spcChart = new SpcChartController("spc-chart-box", "spc-fallback-canvas");
    this.waferMap = new WaferMapController("wafer-map-canvas", "wafer-tooltip", (sid) => {
      this.openSnapshotModal(sid);
    });

    this.client = new EdgeWarRoomClient({
      onTelemetry: (data) => this.handleTelemetry(data),
      onStatusChange: (ok, text) => this.updateConnectionBadge(ok, text)
    });

    this.bindUiEvents();
    this.client.connect();
  }

  bindUiEvents() {
    // SPC metric switcher
    document.querySelectorAll("#spc-metric-tabs .tab-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        document.querySelectorAll("#spc-metric-tabs .tab-btn").forEach((b) => b.classList.remove("active"));
        btn.classList.add("active");
        this.selectedMetric = btn.dataset.metric;
        this.renderSelectedSpc();
      });
    });

    // Host Command Buttons (S2F41)
    document.getElementById("btn-release-hold").addEventListener("click", () => {
      this.dispatchCommand({ action: "RELEASE_HOLD", tool_index: this.selectedToolIdx }, "已發送 LOT_RELEASE");
    });

    document.getElementById("btn-manual-hold").addEventListener("click", () => {
      this.dispatchCommand({ action: "LOT_HOLD", tool_index: this.selectedToolIdx }, "已發送 LOT_HOLD");
    });

    document.getElementById("btn-inject-drift").addEventListener("click", () => {
      this.dispatchCommand({ action: "INJECT_DRIFT", tool_index: this.selectedToolIdx }, "已觸發緩慢參數漂移演練");
    });

    document.getElementById("btn-inject-spike").addEventListener("click", () => {
      this.dispatchCommand({ action: "INJECT_SPIKE", tool_index: this.selectedToolIdx }, "已觸發突發 3σ 異常與 AOI 瑕疵");
    });

    document.getElementById("recipe-form").addEventListener("submit", (e) => {
      e.preventDefault();
      const temp  = parseFloat(document.getElementById("recipe-temp").value);
      const press = parseFloat(document.getElementById("recipe-press").value);
      const rf    = parseFloat(document.getElementById("recipe-rf").value);
      this.dispatchCommand(
        { action: "SET_RECIPE", tool_index: this.selectedToolIdx, temp, press, rf },
        `已下發新 Recipe (T=${temp}°C, P=${press}mTorr, RF=${rf}W)`
      );
    });

    // Toast & Modal buttons
    document.getElementById("toast-close-btn").addEventListener("click", () => {
      document.getElementById("hold-toast").classList.add("hidden");
    });

    document.getElementById("toast-inspect-btn").addEventListener("click", () => {
      if (this.lastSeenAlarmId > 0) this.openSnapshotModal(this.lastSeenAlarmId);
      document.getElementById("hold-toast").classList.add("hidden");
    });

    document.getElementById("modal-close-btn").addEventListener("click", () => {
      document.getElementById("snapshot-modal").classList.add("hidden");
    });

    document.getElementById("modal-ack-btn").addEventListener("click", async () => {
      if (!this.activeSnapshot) return;
      await this.dispatchCommand({ action: "ACK_ALARM", snapshot_id: this.activeSnapshot.snapshot_id }, "已確認警報");
      document.getElementById("snapshot-modal").classList.add("hidden");
    });

    document.getElementById("modal-release-btn").addEventListener("click", async () => {
      if (!this.activeSnapshot) return;
      await this.dispatchCommand({ action: "RELEASE_HOLD", tool_index: this.activeSnapshot.tool_index }, "已解除機台 Lot Hold");
      document.getElementById("snapshot-modal").classList.add("hidden");
    });
  }

  async dispatchCommand(payload, successMsg) {
    const fb = document.getElementById("cmd-feedback");
    try {
      const res = await this.client.sendCommand(payload);
      fb.textContent = res.ok ? `✓ ${successMsg}` : `✕ 指令失敗: ${res.error || "unknown"}`;
    } catch (err) {
      fb.textContent = "✕ 無法連線至 C++ Edge Server";
    }
    setTimeout(() => { fb.textContent = ""; }, 4000);
  }

  updateConnectionBadge(ok, text) {
    const dot = document.getElementById("ws-status-dot");
    const lbl = document.getElementById("ws-status-text");
    dot.className = `dot ${ok ? "dot-run" : "dot-offline"}`;
    lbl.textContent = text;
  }

  handleTelemetry(data) {
    const { summary, tools, alarms } = data;
    this.latestTools = tools;

    // Update topbar & KPI cards
    document.getElementById("hdr-latency").textContent = `${summary.avg_fdc_us.toFixed(1)} µs`;
    document.getElementById("hdr-frames").textContent = summary.total_frames.toLocaleString();
    document.getElementById("hdr-backlog").textContent = summary.ring_backlog;

    document.getElementById("kpi-online").textContent = `${summary.online_tools} / ${summary.total_tools}`;
    document.getElementById("kpi-hold").textContent = summary.hold_count;
    document.getElementById("kpi-yield").textContent = `${summary.fab_yield.toFixed(2)}%`;
    document.getElementById("kpi-avg-us").textContent = `${summary.avg_fdc_us.toFixed(1)} µs`;
    document.getElementById("kpi-max-us").textContent = `峰值: ${summary.max_fdc_us.toFixed(1)} µs (目標 <10,000 µs)`;

    // Record sliding history per tool
    const nowLabel = new Date().toLocaleTimeString("en-GB", { hour12: false });
    tools.forEach((t, idx) => {
      if (!t.online) return;
      const hist = this.toolHistories[idx];
      hist.push({ label: nowLabel, temp: t.temp, press: t.press, rf: t.rf });
      if (hist.length > MAX_SPC_POINTS) hist.shift();
    });

    this.renderToolGrid(tools);
    this.renderSelectedHeaderAndSpc();
    this.renderAlarmTable(alarms);
    this.checkNewHoldToast(alarms);

    // Refresh Wafer Map every ~600ms
    const nowMs = Date.now();
    if (nowMs - this.lastWaferFetchMs > 600) {
      this.lastWaferFetchMs = nowMs;
      this.refreshWaferMap();
    }
  }

  renderToolGrid(tools) {
    const grid = document.getElementById("tool-grid");
    grid.innerHTML = "";

    tools.forEach((t) => {
      const card = document.createElement("div");
      const effectiveState = t.online ? t.state : "IDLE";
      card.className = `tool-card state-${effectiveState}${t.index === this.selectedToolIdx ? " selected" : ""}`;
      card.addEventListener("click", () => this.selectTool(t.index));

      const dotCls = !t.online ? "dot-offline" : effectiveState === "HOLD" ? "dot-hold" : effectiveState === "WARN" ? "dot-warn" : "dot-run";
      const badgeText = t.online ? effectiveState : "OFFLINE";

      card.innerHTML = `
        <div class="tool-top">
          <span class="tool-id">${t.id}</span>
          <span class="status-badge badge-${effectiveState}">
            <i class="dot ${dotCls}"></i>${badgeText}
          </span>
        </div>
        <div class="tool-meta">
          <span>${t.lot_id || "--"}</span>
          <span>Wafer #${t.wafer_id || "--"}</span>
        </div>
        <div class="tool-metrics">
          <div><span>Temp</span><strong>${t.temp.toFixed(1)}°C</strong></div>
          <div><span>Press</span><strong>${t.press.toFixed(1)}</strong></div>
          <div><span>RF</span><strong>${t.rf.toFixed(0)}W</strong></div>
        </div>
        <div class="tool-footer">
          <span>Z: ${t.max_z.toFixed(2)}σ</span>
          <span>Yield: ${t.yield.toFixed(1)}%</span>
        </div>
      `;
      grid.appendChild(card);
    });
  }

  selectTool(index) {
    this.selectedToolIdx = index;
    const t = this.latestTools[index];
    if (t) {
      document.getElementById("recipe-temp").value  = t.target_temp.toFixed(1);
      document.getElementById("recipe-press").value = t.target_press.toFixed(1);
      document.getElementById("recipe-rf").value    = t.target_rf.toFixed(0);
    }
    this.renderToolGrid(this.latestTools);
    this.renderSelectedHeaderAndSpc();
    this.refreshWaferMap();
  }

  renderSelectedHeaderAndSpc() {
    const t = this.latestTools[this.selectedToolIdx];
    if (!t) return;
    document.getElementById("kpi-selected-tool").textContent = t.id;
    document.getElementById("kpi-selected-lot").textContent  = `${t.lot_id} / Wafer #${t.wafer_id}`;
    document.getElementById("spc-tool-label").textContent    = t.id;
    document.getElementById("wafer-tool-label").textContent  = t.id;
    document.getElementById("ctrl-tool-id").textContent      = t.id;
    this.renderSelectedSpc();
  }

  renderSelectedSpc() {
    const t = this.latestTools[this.selectedToolIdx];
    if (!t) return;
    const meta = METRIC_META[this.selectedMetric];
    const hist = this.toolHistories[this.selectedToolIdx];
    const points = hist.map((h) => ({ label: h.label, val: h[meta.field] }));

    const target = t[meta.targetField] || 0;
    const meanVal = points.length >= 5
      ? points.reduce((acc, p) => acc + p.val, 0) / points.length
      : target;
    const variance = points.length >= 5
      ? points.reduce((acc, p) => acc + (p.val - meanVal) ** 2, 0) / points.length
      : meta.minSigma ** 2;
    const stdVal = Math.max(Math.sqrt(variance), meta.minSigma);

    const cur = t[meta.field];
    const zMap = { temp: t.z_temp, press: t.z_press, rf: t.z_rf };
    const zVal = zMap[this.selectedMetric] || 0;

    document.getElementById("spc-cur-val").textContent  = `${cur.toFixed(2)} ${meta.unit}`;
    document.getElementById("spc-mean-val").textContent = `${meanVal.toFixed(2)} ${meta.unit}`;
    document.getElementById("spc-ucl-val").textContent  = `${(meanVal + 3 * stdVal).toFixed(2)} ${meta.unit}`;
    document.getElementById("spc-lcl-val").textContent  = `${(meanVal - 3 * stdVal).toFixed(2)} ${meta.unit}`;
    document.getElementById("spc-z-val").textContent    = `${zVal.toFixed(2)}σ`;

    this.spcChart.render(points, meta, meanVal, stdVal);
  }

  async refreshWaferMap() {
    try {
      const waferData = await this.client.fetchWaferMap(this.selectedToolIdx);
      const t = this.latestTools[this.selectedToolIdx];
      document.getElementById("wafer-pass-cnt").textContent = waferData.pass_dies || 0;
      document.getElementById("wafer-fail-cnt").textContent = waferData.fail_dies || 0;
      this.waferMap.update(waferData, t ? { x: t.die_x, y: t.die_y } : null);
    } catch {
      // Ignore transient polling error
    }
  }

  renderAlarmTable(alarms) {
    const tbody = document.getElementById("alarm-tbody");
    if (!alarms || alarms.length === 0) {
      tbody.innerHTML = '<tr><td colspan="5" class="empty-cell">目前無異常警報 — 全線良率正常</td></tr>';
      return;
    }

    tbody.innerHTML = "";
    alarms.forEach((a) => {
      const tr = document.createElement("tr");
      tr.innerHTML = `
        <td class="mono">#${a.snapshot_id}</td>
        <td class="mono"><strong>${a.tool_id}</strong><br><small>Die (${a.die_x},${a.die_y})</small></td>
        <td>${a.reason}<br><small class="mono">${a.defect_class}</small></td>
        <td class="mono">${a.z_score.toFixed(2)}σ<br><small>${a.fdc_us.toFixed(1)} µs</small></td>
        <td></td>
      `;
      const actionCell = tr.lastElementChild;
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "btn btn-sm btn-primary";
      btn.textContent = "檢視 AOI";
      btn.addEventListener("click", () => this.openSnapshotModal(a.snapshot_id));
      actionCell.appendChild(btn);

      if (a.acknowledged) {
        const ack = document.createElement("span");
        ack.style.marginLeft = "6px";
        ack.style.color = "#10b981";
        ack.textContent = "✓";
        actionCell.appendChild(ack);
      }
      tbody.appendChild(tr);
    });
  }

  checkNewHoldToast(alarms) {
    if (!alarms || alarms.length === 0) return;
    const newest = alarms[0];
    if (newest.snapshot_id > this.lastSeenAlarmId) {
      const isInitialBurst = this.lastSeenAlarmId === 0;
      this.lastSeenAlarmId = newest.snapshot_id;
      if (!isInitialBurst && newest.z_score >= 3.0) {
        document.getElementById("toast-title").textContent = `3σ Auto Lot Hold — ${newest.tool_id}`;
        document.getElementById("toast-msg").textContent =
          `${newest.reason} (Z=${newest.z_score.toFixed(2)}σ, 攔截耗時 ${newest.fdc_us.toFixed(1)} µs)`;
        document.getElementById("hold-toast").classList.remove("hidden");
      }
    }
  }

  async openSnapshotModal(snapshotId) {
    try {
      const snap = await this.client.fetchSnapshot(snapshotId);
      if (snap.error) return;
      this.activeSnapshot = snap;

      document.getElementById("modal-snap-title").textContent =
        `AOI 異常快照 #${snap.snapshot_id} — ${snap.tool_id} (Die ${snap.die_x}, ${snap.die_y})`;
      document.getElementById("modal-snap-meta").textContent =
        `Lot: ${snap.lot_id} | Wafer #${snap.wafer_id} | ${snap.reason} | FDC: ${snap.fdc_us.toFixed(1)} µs`;

      this.drawGrayscalePatch("aoi-raw-canvas", snap.raw_patch, snap.aoi.dim, false);
      this.drawGrayscalePatch("aoi-edge-canvas", snap.edge_patch, snap.aoi.dim, true);

      document.getElementById("modal-aoi-metrics").innerHTML = `
        <div>瑕疵分類: <strong>${snap.aoi.defect_class}</strong></div>
        <div>Z-Score: <strong>${snap.z_score.toFixed(2)}σ</strong></div>
        <div>Edge Energy: <strong>${snap.aoi.edge_energy.toFixed(2)}</strong></div>
        <div>對比度 Contrast: <strong>${snap.aoi.contrast.toFixed(2)}</strong></div>
        <div>異常面積佔比: <strong>${snap.aoi.defect_area_pct.toFixed(2)}%</strong></div>
        <div>處理延遲: <strong>${snap.fdc_us.toFixed(1)} µs</strong></div>
      `;

      document.getElementById("snapshot-modal").classList.remove("hidden");
    } catch (err) {
      console.error("Snapshot fetch failed:", err);
    }
  }

  drawGrayscalePatch(canvasId, pixels, dim, heatmapTint) {
    const canvas = document.getElementById(canvasId);
    const ctx = canvas.getContext("2d");
    const img = ctx.createImageData(dim, dim);
    for (let i = 0; i < pixels.length; i++) {
      const v = pixels[i];
      const off = i * 4;
      if (heatmapTint) {
        img.data[off]     = Math.min(255, v * 2);
        img.data[off + 1] = Math.min(255, Math.floor(v * 0.8));
        img.data[off + 2] = Math.max(0, 255 - v);
      } else {
        img.data[off]     = v;
        img.data[off + 1] = v;
        img.data[off + 2] = v;
      }
      img.data[off + 3] = 255;
    }

    const offscreen = document.createElement("canvas");
    offscreen.width = dim;
    offscreen.height = dim;
    offscreen.getContext("2d").putImageData(img, 0, 0);

    ctx.imageSmoothingEnabled = false;
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    ctx.drawImage(offscreen, 0, 0, canvas.width, canvas.height);
  }
}

document.addEventListener("DOMContentLoaded", () => {
  new WarRoomApp();
});
