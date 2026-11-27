#pragma once

#include "protocol.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace edge {

constexpr size_t MAX_TOOLS            = 10;
constexpr size_t FDC_WINDOW_SIZE      = 30;  // Sliding window for mean & sigma
constexpr size_t HISTORY_RING_LEN     = 300; // Per-tool recent telemetry retention
constexpr size_t WAFER_GRID_DIM       = 25;  // 25x25 wafer map

struct ToolStats {
    double mean_temp  = 0.0;
    double std_temp   = 0.0;
    double z_temp     = 0.0;

    double mean_press = 0.0;
    double std_press  = 0.0;
    double z_press    = 0.0;

    double mean_rf    = 0.0;
    double std_rf     = 0.0;
    double z_rf       = 0.0;

    double max_z_score = 0.0;
};

struct AoiFeatures {
    double      edge_energy    = 0.0;
    double      contrast       = 0.0;
    double      defect_area_pc = 0.0;
    std::string defect_class   = "CLEAN";
};

struct AnomalySnapshot {
    uint64_t    snapshot_id  = 0;
    uint16_t    tool_index   = 0;
    std::string tool_id;
    std::string lot_id;
    uint32_t    wafer_id     = 0;
    uint8_t     die_x        = 0;
    uint8_t     die_y        = 0;
    uint64_t    timestamp_ms = 0;
    double      z_score      = 0.0;
    double      fdc_us       = 0.0;
    std::string reason;
    AoiFeatures aoi;
    std::array<uint8_t, secs::AOI_PATCH_BYTES> raw_patch{};
    std::array<uint8_t, secs::AOI_PATCH_BYTES> edge_patch{};
    bool        acknowledged = false;
};

struct WaferDieStatus {
    uint8_t  status      = 0; // 0=untested, 1=pass, 2=warn/drift, 3=defect/fail
    uint64_t snapshot_id = 0;
};

struct ToolRuntime {
    bool              online        = false;
    secs::TelemetryFrame latest{};
    ToolStats         stats{};
    std::deque<double> win_temp;
    std::deque<double> win_press;
    std::deque<double> win_rf;
    std::deque<secs::TelemetryFrame> recent_ring; // 5-min rolling retention
    double            last_fdc_us   = 0.0;
    bool              auto_hold     = false;
    std::string       hold_reason;
    uint64_t          total_frames  = 0;
    uint64_t          alarm_count   = 0;
    uint32_t          pass_dies     = 0;
    uint32_t          fail_dies     = 0;
    std::array<WaferDieStatus, WAFER_GRID_DIM * WAFER_GRID_DIM> wafer_map{};
};

struct FdcDecision {
    bool        trigger_hold   = false;
    bool        trigger_warn   = false;
    double      fdc_latency_us = 0.0;
    double      max_z_score    = 0.0;
    std::string reason;
    uint64_t    snapshot_id    = 0;
};

class FdcEngine {
public:
    explicit FdcEngine(std::string snapshot_dir);

    // Evaluates one decoded SECS-II frame in < 10ms using sliding window Z-score
    // and AOI edge-feature extraction.
    FdcDecision process_frame(const secs::TelemetryFrame& frame);

    void mark_tool_offline(uint16_t tool_index);
    bool acknowledge_alarm(uint64_t snapshot_id);
    bool release_tool_hold(uint16_t tool_index);

    // JSON serializers for WebSocket broadcast and REST endpoints
    std::string build_telemetry_json(size_t ring_backlog, uint64_t dropped_frames) const;
    std::string build_snapshot_json(uint64_t snapshot_id) const;
    std::string build_wafer_map_json(uint16_t tool_index) const;
    std::string build_status_json(size_t ring_backlog, uint64_t dropped_frames) const;

    static bool is_valid_wafer_die(int x, int y);

private:
    static void compute_window_stats(const std::deque<double>& win,
                                     double current_val,
                                     double baseline_target,
                                     double min_sigma,
                                     double& out_mean,
                                     double& out_std,
                                     double& out_z);

    static AoiFeatures preprocess_aoi_patch(
        const std::array<uint8_t, secs::AOI_PATCH_BYTES>& raw,
        std::array<uint8_t, secs::AOI_PATCH_BYTES>& out_edges,
        bool has_defect_hint);

    void persist_snapshot_pgm(const AnomalySnapshot& snap);

    mutable std::mutex mutex_;
    std::array<ToolRuntime, MAX_TOOLS> tools_;
    std::deque<AnomalySnapshot> alarm_history_;
    std::unordered_map<uint64_t, AnomalySnapshot> snapshot_store_;
    uint64_t next_snapshot_id_ = 1;
    uint64_t total_processed_  = 0;
    double   avg_fdc_us_       = 0.0;
    double   max_fdc_us_       = 0.0;
    std::string snapshot_dir_;
};

} // namespace edge
