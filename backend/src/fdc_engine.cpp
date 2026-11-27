#include "fdc_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <direct.h>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace edge {

namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

const char* state_to_str(uint8_t state, bool auto_hold) {
    if (auto_hold || state == static_cast<uint8_t>(secs::ToolState::HOLD)) return "HOLD";
    if (state == static_cast<uint8_t>(secs::ToolState::WARN)) return "WARN";
    if (state == static_cast<uint8_t>(secs::ToolState::IDLE)) return "IDLE";
    return "RUN";
}

} // namespace

FdcEngine::FdcEngine(std::string snapshot_dir)
    : snapshot_dir_(std::move(snapshot_dir)) {
    if (!snapshot_dir_.empty()) {
        _mkdir(snapshot_dir_.c_str());
    }
    for (size_t i = 0; i < MAX_TOOLS; ++i) {
        std::snprintf(tools_[i].latest.tool_id, sizeof(tools_[i].latest.tool_id),
                      i < 5 ? "ETCH-%02zu" : "LITH-%02zu", i < 5 ? (i + 1) : (i - 4));
        std::snprintf(tools_[i].latest.tool_type, sizeof(tools_[i].latest.tool_type),
                      i < 5 ? "DRY_ETCH" : "EUV_LITHO");
        tools_[i].latest.tool_index = static_cast<uint16_t>(i);
    }
}

bool FdcEngine::is_valid_wafer_die(int x, int y) {
    const double cx = (WAFER_GRID_DIM - 1) * 0.5;
    const double cy = (WAFER_GRID_DIM - 1) * 0.5;
    const double dx = x - cx;
    const double dy = y - cy;
    return (dx * dx + dy * dy) <= (cx * cx + 1.5);
}

void FdcEngine::compute_window_stats(const std::deque<double>& win,
                                     double current_val,
                                     double baseline_target,
                                     double min_sigma,
                                     double& out_mean,
                                     double& out_std,
                                     double& out_z) {
    if (win.size() < 8) {
        out_mean = baseline_target;
        out_std  = min_sigma;
        out_z    = std::abs(current_val - baseline_target) / (min_sigma * 2.0);
        return;
    }

    double sum = 0.0;
    for (double v : win) sum += v;
    out_mean = sum / static_cast<double>(win.size());

    double sq = 0.0;
    for (double v : win) {
        double d = v - out_mean;
        sq += d * d;
    }
    double variance = sq / static_cast<double>(win.size());
    out_std = std::max(std::sqrt(variance), min_sigma);

    // Combine local sliding-window Z-score and target drift Z-score so both
    // sudden spikes and slow parameter drift are caught reliably.
    double z_win    = std::abs(current_val - out_mean) / out_std;
    double z_target = std::abs(current_val - baseline_target) / (min_sigma * 2.2);
    out_z = std::max(z_win, z_target);
}

AoiFeatures FdcEngine::preprocess_aoi_patch(
    const std::array<uint8_t, secs::AOI_PATCH_BYTES>& raw,
    std::array<uint8_t, secs::AOI_PATCH_BYTES>& out_edges,
    bool has_defect_hint) {

    AoiFeatures feat{};
    out_edges.fill(0);

    double sum = 0.0;
    for (uint8_t px : raw) sum += px;
    double mean = sum / static_cast<double>(secs::AOI_PATCH_BYTES);

    double var_acc = 0.0;
    for (uint8_t px : raw) {
        double d = px - mean;
        var_acc += d * d;
    }
    feat.contrast = std::sqrt(var_acc / static_cast<double>(secs::AOI_PATCH_BYTES));

    // Fast 3x3 Sobel-like gradient magnitude for edge feature extraction
    double edge_sum = 0.0;
    size_t high_grad_pixels = 0;
    constexpr int D = static_cast<int>(secs::AOI_PATCH_DIM);
    for (int y = 1; y < D - 1; ++y) {
        for (int x = 1; x < D - 1; ++x) {
            auto at = [&](int px, int py) -> int {
                return static_cast<int>(raw[static_cast<size_t>(py * D + px)]);
            };
            int gx = -at(x - 1, y - 1) + at(x + 1, y - 1)
                     - 2 * at(x - 1, y) + 2 * at(x + 1, y)
                     - at(x - 1, y + 1) + at(x + 1, y + 1);
            int gy = -at(x - 1, y - 1) - 2 * at(x, y - 1) - at(x + 1, y - 1)
                     + at(x - 1, y + 1) + 2 * at(x, y + 1) + at(x + 1, y + 1);
            int mag = std::min(255, (std::abs(gx) + std::abs(gy)) / 4);
            out_edges[static_cast<size_t>(y * D + x)] = static_cast<uint8_t>(mag);
            edge_sum += mag;
            if (mag > 48) ++high_grad_pixels;
        }
    }

    feat.edge_energy = edge_sum / static_cast<double>(secs::AOI_PATCH_BYTES);
    feat.defect_area_pc = (100.0 * static_cast<double>(high_grad_pixels)) /
                          static_cast<double>(secs::AOI_PATCH_BYTES);

    if (has_defect_hint || feat.defect_area_pc > 7.5 || feat.contrast > 34.0) {
        if (feat.edge_energy > 28.0 && feat.defect_area_pc > 10.0) {
            feat.defect_class = "MICRO_SCRATCH";
        } else if (feat.contrast > 36.0) {
            feat.defect_class = "PARTICLE_CONTAM";
        } else {
            feat.defect_class = "ETCH_RESIDUE";
        }
    } else {
        feat.defect_class = "CLEAN";
    }
    return feat;
}

void FdcEngine::persist_snapshot_pgm(const AnomalySnapshot& snap) {
    if (snapshot_dir_.empty()) return;
    char fname[128];
    std::snprintf(fname, sizeof(fname), "%s/snap_%llu_%s_d%u_%u.pgm",
                  snapshot_dir_.c_str(),
                  static_cast<unsigned long long>(snap.snapshot_id),
                  snap.tool_id.c_str(),
                  snap.die_x, snap.die_y);
    std::ofstream ofs(fname, std::ios::binary);
    if (!ofs) return;
    ofs << "P5\n" << secs::AOI_PATCH_DIM << " " << secs::AOI_PATCH_DIM << "\n255\n";
    ofs.write(reinterpret_cast<const char*>(snap.raw_patch.data()),
              static_cast<std::streamsize>(snap.raw_patch.size()));
}

FdcDecision FdcEngine::process_frame(const secs::TelemetryFrame& frame) {
    const auto t0 = std::chrono::steady_clock::now();
    FdcDecision decision{};

    if (frame.tool_index >= MAX_TOOLS) {
        return decision;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ToolRuntime& tool = tools_[frame.tool_index];
    tool.online = true;
    tool.latest = frame;
    tool.total_frames++;

    // Keep 5-minute rolling raw telemetry in memory (Zero-disk during normal run)
    if (tool.recent_ring.size() >= HISTORY_RING_LEN) {
        tool.recent_ring.pop_front();
    }
    tool.recent_ring.push_back(frame);

    // Reset wafer map on new wafer ID
    if (tool.recent_ring.size() >= 2) {
        const auto& prev = tool.recent_ring[tool.recent_ring.size() - 2];
        if (prev.wafer_id != frame.wafer_id) {
            tool.wafer_map.fill(WaferDieStatus{});
            tool.pass_dies = 0;
            tool.fail_dies = 0;
        }
    }

    // 1. Sliding window Z-score (3-Sigma rule)
    compute_window_stats(tool.win_temp, frame.temperature_c, frame.target_temp_c, 0.35,
                         tool.stats.mean_temp, tool.stats.std_temp, tool.stats.z_temp);
    compute_window_stats(tool.win_press, frame.pressure_mtorr, frame.target_press, 1.2,
                         tool.stats.mean_press, tool.stats.std_press, tool.stats.z_press);
    compute_window_stats(tool.win_rf, frame.rf_power_w, frame.target_rf_w, 4.5,
                         tool.stats.mean_rf, tool.stats.std_rf, tool.stats.z_rf);

    tool.stats.max_z_score = std::max({tool.stats.z_temp, tool.stats.z_press, tool.stats.z_rf});
    decision.max_z_score = tool.stats.max_z_score;

    // Only feed non-extreme points into baseline window so anomalies don't poison baseline
    if (tool.stats.max_z_score < 2.8) {
        if (tool.win_temp.size() >= FDC_WINDOW_SIZE)  tool.win_temp.pop_front();
        if (tool.win_press.size() >= FDC_WINDOW_SIZE) tool.win_press.pop_front();
        if (tool.win_rf.size() >= FDC_WINDOW_SIZE)    tool.win_rf.pop_front();
        tool.win_temp.push_back(frame.temperature_c);
        tool.win_press.push_back(frame.pressure_mtorr);
        tool.win_rf.push_back(frame.rf_power_w);
    }

    // 2. Check 3-Sigma excursion or AOI defect
    const bool sigma_fault = (tool.stats.max_z_score >= 3.0);
    const bool sigma_warn  = (!sigma_fault && tool.stats.max_z_score >= 2.2);
    const bool aoi_fault   = (frame.aoi_has_defect != 0);

    std::string fault_metric;
    if (tool.stats.z_temp >= tool.stats.z_press && tool.stats.z_temp >= tool.stats.z_rf) {
        fault_metric = "Temperature 3-Sigma Excursion";
    } else if (tool.stats.z_press >= tool.stats.z_rf) {
        fault_metric = "Chamber Pressure Drift";
    } else {
        fault_metric = "RF Power Instability";
    }

    const size_t die_idx = static_cast<size_t>(frame.die_y) * WAFER_GRID_DIM + frame.die_x;
    const bool valid_die = (frame.die_x < WAFER_GRID_DIM && frame.die_y < WAFER_GRID_DIM &&
                            is_valid_wafer_die(frame.die_x, frame.die_y));

    if (sigma_fault || aoi_fault) {
        // Trigger AOI preprocessing & snapshot persistence ONLY on anomaly
        std::array<uint8_t, secs::AOI_PATCH_BYTES> edges{};
        AoiFeatures aoi = preprocess_aoi_patch(frame.aoi_patch, edges, aoi_fault);

        AnomalySnapshot snap;
        snap.snapshot_id  = next_snapshot_id_++;
        snap.tool_index   = frame.tool_index;
        snap.tool_id      = frame.tool_id;
        snap.lot_id       = frame.lot_id;
        snap.wafer_id     = frame.wafer_id;
        snap.die_x        = frame.die_x;
        snap.die_y        = frame.die_y;
        snap.timestamp_ms = frame.timestamp_ms;
        snap.z_score      = tool.stats.max_z_score;
        snap.reason       = aoi_fault && !sigma_fault
                              ? ("AOI Defect: " + aoi.defect_class)
                              : fault_metric;
        snap.aoi          = aoi;
        snap.raw_patch    = frame.aoi_patch;
        snap.edge_patch   = edges;

        const auto t1 = std::chrono::steady_clock::now();
        snap.fdc_us = std::chrono::duration<double, std::micro>(t1 - t0).count();

        if (!tool.auto_hold && sigma_fault) {
            tool.auto_hold   = true;
            tool.hold_reason = snap.reason;
            decision.trigger_hold = true;
        }
        if (sigma_fault || aoi_fault) {
            tool.alarm_count++;
        }

        if (valid_die) {
            if (tool.wafer_map[die_idx].status == 1 && tool.pass_dies > 0) tool.pass_dies--;
            if (tool.wafer_map[die_idx].status != 3) tool.fail_dies++;
            tool.wafer_map[die_idx].status      = 3;
            tool.wafer_map[die_idx].snapshot_id = snap.snapshot_id;
        }

        persist_snapshot_pgm(snap);

        // Retain up to 80 recent snapshots in memory
        snapshot_store_[snap.snapshot_id] = snap;
        alarm_history_.push_front(snap);
        while (alarm_history_.size() > 80) {
            uint64_t old_id = alarm_history_.back().snapshot_id;
            alarm_history_.pop_back();
            snapshot_store_.erase(old_id);
        }

        decision.snapshot_id = snap.snapshot_id;
        decision.reason      = snap.reason;
    } else if (sigma_warn) {
        decision.trigger_warn = true;
        decision.reason       = "Warning: " + fault_metric;
        if (valid_die && tool.wafer_map[die_idx].status == 0) {
            tool.wafer_map[die_idx].status = 2;
            tool.pass_dies++;
        }
    } else {
        if (valid_die && tool.wafer_map[die_idx].status == 0) {
            tool.wafer_map[die_idx].status = 1;
            tool.pass_dies++;
        }
    }

    const auto t_end = std::chrono::steady_clock::now();
    const double us = std::chrono::duration<double, std::micro>(t_end - t0).count();
    tool.last_fdc_us = us;
    decision.fdc_latency_us = us;

    total_processed_++;
    avg_fdc_us_ = avg_fdc_us_ + (us - avg_fdc_us_) / static_cast<double>(std::min<uint64_t>(total_processed_, 200));
    max_fdc_us_ = std::max(max_fdc_us_, us);

    return decision;
}

void FdcEngine::mark_tool_offline(uint16_t tool_index) {
    if (tool_index >= MAX_TOOLS) return;
    std::lock_guard<std::mutex> lock(mutex_);
    tools_[tool_index].online = false;
}

bool FdcEngine::acknowledge_alarm(uint64_t snapshot_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = snapshot_store_.find(snapshot_id);
    if (it == snapshot_store_.end()) return false;
    it->second.acknowledged = true;
    for (auto& a : alarm_history_) {
        if (a.snapshot_id == snapshot_id) {
            a.acknowledged = true;
            break;
        }
    }
    return true;
}

bool FdcEngine::release_tool_hold(uint16_t tool_index) {
    if (tool_index >= MAX_TOOLS) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    tools_[tool_index].auto_hold = false;
    tools_[tool_index].hold_reason.clear();
    tools_[tool_index].win_temp.clear();
    tools_[tool_index].win_press.clear();
    tools_[tool_index].win_rf.clear();
    return true;
}

std::string FdcEngine::build_telemetry_json(size_t ring_backlog, uint64_t dropped_frames) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::ostringstream os;
    os << std::fixed << std::setprecision(2);

    uint32_t total_pass = 0;
    uint32_t total_fail = 0;
    size_t   hold_count = 0;
    size_t   online_cnt = 0;
    for (const auto& t : tools_) {
        if (t.online) online_cnt++;
        if (t.auto_hold || t.latest.tool_state == static_cast<uint8_t>(secs::ToolState::HOLD)) hold_count++;
        total_pass += t.pass_dies;
        total_fail += t.fail_dies;
    }
    double fab_yield = (total_pass + total_fail) > 0
                           ? (100.0 * total_pass / static_cast<double>(total_pass + total_fail))
                           : 100.0;

    os << "{"
       << "\"type\":\"telemetry\","
       << "\"summary\":{"
       << "\"online_tools\":" << online_cnt << ","
       << "\"total_tools\":" << MAX_TOOLS << ","
       << "\"hold_count\":" << hold_count << ","
       << "\"fab_yield\":" << fab_yield << ","
       << "\"total_frames\":" << total_processed_ << ","
       << "\"avg_fdc_us\":" << avg_fdc_us_ << ","
       << "\"max_fdc_us\":" << max_fdc_us_ << ","
       << "\"ring_backlog\":" << ring_backlog << ","
       << "\"dropped_frames\":" << dropped_frames
       << "},"
       << "\"tools\":[";

    for (size_t i = 0; i < MAX_TOOLS; ++i) {
        const auto& t = tools_[i];
        const double tool_yield = (t.pass_dies + t.fail_dies) > 0
                                      ? (100.0 * t.pass_dies / static_cast<double>(t.pass_dies + t.fail_dies))
                                      : 100.0;
        if (i > 0) os << ",";
        os << "{"
           << "\"index\":" << i << ","
           << "\"id\":\"" << json_escape(t.latest.tool_id) << "\","
           << "\"type\":\"" << json_escape(t.latest.tool_type) << "\","
           << "\"online\":" << (t.online ? "true" : "false") << ","
           << "\"state\":\"" << state_to_str(t.latest.tool_state, t.auto_hold) << "\","
           << "\"lot_id\":\"" << json_escape(t.latest.lot_id) << "\","
           << "\"wafer_id\":" << t.latest.wafer_id << ","
           << "\"die_x\":" << static_cast<int>(t.latest.die_x) << ","
           << "\"die_y\":" << static_cast<int>(t.latest.die_y) << ","
           << "\"timestamp_ms\":" << t.latest.timestamp_ms << ","
           << "\"temp\":" << t.latest.temperature_c << ","
           << "\"press\":" << t.latest.pressure_mtorr << ","
           << "\"rf\":" << t.latest.rf_power_w << ","
           << "\"target_temp\":" << t.latest.target_temp_c << ","
           << "\"target_press\":" << t.latest.target_press << ","
           << "\"target_rf\":" << t.latest.target_rf_w << ","
           << "\"z_temp\":" << t.stats.z_temp << ","
           << "\"z_press\":" << t.stats.z_press << ","
           << "\"z_rf\":" << t.stats.z_rf << ","
           << "\"max_z\":" << t.stats.max_z_score << ","
           << "\"mean_temp\":" << t.stats.mean_temp << ","
           << "\"std_temp\":" << t.stats.std_temp << ","
           << "\"fdc_us\":" << t.last_fdc_us << ","
           << "\"yield\":" << tool_yield << ","
           << "\"alarm_count\":" << t.alarm_count << ","
           << "\"hold_reason\":\"" << json_escape(t.hold_reason) << "\""
           << "}";
    }
    os << "],\"alarms\":[";

    const size_t max_alarms = std::min<size_t>(alarm_history_.size(), 25);
    for (size_t i = 0; i < max_alarms; ++i) {
        const auto& a = alarm_history_[i];
        if (i > 0) os << ",";
        os << "{"
           << "\"snapshot_id\":" << a.snapshot_id << ","
           << "\"tool_index\":" << a.tool_index << ","
           << "\"tool_id\":\"" << json_escape(a.tool_id) << "\","
           << "\"lot_id\":\"" << json_escape(a.lot_id) << "\","
           << "\"wafer_id\":" << a.wafer_id << ","
           << "\"die_x\":" << static_cast<int>(a.die_x) << ","
           << "\"die_y\":" << static_cast<int>(a.die_y) << ","
           << "\"timestamp_ms\":" << a.timestamp_ms << ","
           << "\"z_score\":" << a.z_score << ","
           << "\"fdc_us\":" << a.fdc_us << ","
           << "\"reason\":\"" << json_escape(a.reason) << "\","
           << "\"defect_class\":\"" << json_escape(a.aoi.defect_class) << "\","
           << "\"acknowledged\":" << (a.acknowledged ? "true" : "false")
           << "}";
    }
    os << "]}";
    return os.str();
}

std::string FdcEngine::build_snapshot_json(uint64_t snapshot_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = snapshot_store_.find(snapshot_id);
    if (it == snapshot_store_.end()) {
        return "{\"error\":\"snapshot not found\"}";
    }
    const auto& s = it->second;
    std::ostringstream os;
    os << std::fixed << std::setprecision(2)
       << "{"
       << "\"snapshot_id\":" << s.snapshot_id << ","
       << "\"tool_index\":" << s.tool_index << ","
       << "\"tool_id\":\"" << json_escape(s.tool_id) << "\","
       << "\"lot_id\":\"" << json_escape(s.lot_id) << "\","
       << "\"wafer_id\":" << s.wafer_id << ","
       << "\"die_x\":" << static_cast<int>(s.die_x) << ","
       << "\"die_y\":" << static_cast<int>(s.die_y) << ","
       << "\"timestamp_ms\":" << s.timestamp_ms << ","
       << "\"z_score\":" << s.z_score << ","
       << "\"fdc_us\":" << s.fdc_us << ","
       << "\"reason\":\"" << json_escape(s.reason) << "\","
       << "\"aoi\":{"
       << "\"dim\":" << secs::AOI_PATCH_DIM << ","
       << "\"defect_class\":\"" << json_escape(s.aoi.defect_class) << "\","
       << "\"edge_energy\":" << s.aoi.edge_energy << ","
       << "\"contrast\":" << s.aoi.contrast << ","
       << "\"defect_area_pct\":" << s.aoi.defect_area_pc
       << "},"
       << "\"raw_patch\":[";
    for (size_t i = 0; i < s.raw_patch.size(); ++i) {
        if (i > 0) os << ",";
        os << static_cast<int>(s.raw_patch[i]);
    }
    os << "],\"edge_patch\":[";
    for (size_t i = 0; i < s.edge_patch.size(); ++i) {
        if (i > 0) os << ",";
        os << static_cast<int>(s.edge_patch[i]);
    }
    os << "]}";
    return os.str();
}

std::string FdcEngine::build_wafer_map_json(uint16_t tool_index) const {
    if (tool_index >= MAX_TOOLS) {
        return "{\"error\":\"invalid tool index\"}";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& t = tools_[tool_index];
    std::ostringstream os;
    os << "{"
       << "\"tool_index\":" << tool_index << ","
       << "\"tool_id\":\"" << json_escape(t.latest.tool_id) << "\","
       << "\"wafer_id\":" << t.latest.wafer_id << ","
       << "\"dim\":" << WAFER_GRID_DIM << ","
       << "\"pass_dies\":" << t.pass_dies << ","
       << "\"fail_dies\":" << t.fail_dies << ","
       << "\"dies\":[";
    bool first = true;
    for (int y = 0; y < static_cast<int>(WAFER_GRID_DIM); ++y) {
        for (int x = 0; x < static_cast<int>(WAFER_GRID_DIM); ++x) {
            if (!is_valid_wafer_die(x, y)) continue;
            const auto& d = t.wafer_map[static_cast<size_t>(y) * WAFER_GRID_DIM + static_cast<size_t>(x)];
            if (!first) os << ",";
            first = false;
            os << "{\"x\":" << x
               << ",\"y\":" << y
               << ",\"s\":" << static_cast<int>(d.status)
               << ",\"sid\":" << d.snapshot_id
               << "}";
        }
    }
    os << "]}";
    return os.str();
}

std::string FdcEngine::build_status_json(size_t ring_backlog, uint64_t dropped_frames) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::ostringstream os;
    os << std::fixed << std::setprecision(2)
       << "{"
       << "\"status\":\"ok\","
       << "\"total_processed\":" << total_processed_ << ","
       << "\"avg_fdc_us\":" << avg_fdc_us_ << ","
       << "\"max_fdc_us\":" << max_fdc_us_ << ","
       << "\"ring_backlog\":" << ring_backlog << ","
       << "\"dropped_frames\":" << dropped_frames << ","
       << "\"snapshots_retained\":" << snapshot_store_.size()
       << "}";
    return os.str();
}

} // namespace edge
