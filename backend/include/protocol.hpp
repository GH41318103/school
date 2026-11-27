#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace secs {

// HSMS / SECS-II Binary Frame Constants
constexpr uint32_t HSMS_MAGIC_SESSION_BASE = 0x0100;
constexpr uint8_t  STYPE_DATA_MSG          = 0x00;
constexpr uint8_t  STREAM_DATA_COLLECTION  = 6;
constexpr uint8_t  FUNC_EVENT_REPORT       = 11; // S6F11: Trace / Event Report
constexpr uint8_t  STREAM_HOST_COMMAND     = 2;
constexpr uint8_t  FUNC_HOST_CMD_SEND      = 41; // S2F41: Host Command Send

constexpr size_t   AOI_PATCH_DIM           = 32;
constexpr size_t   AOI_PATCH_BYTES         = AOI_PATCH_DIM * AOI_PATCH_DIM; // 1024 bytes grayscale

enum class CommandCode : uint8_t {
    LOT_HOLD      = 1,
    LOT_RELEASE   = 2,
    SET_RECIPE    = 3,
    INJECT_DRIFT  = 4,
    INJECT_SPIKE  = 5,
    ACK_ALARM     = 6
};

enum class ToolState : uint8_t {
    RUN   = 0,
    WARN  = 1,
    HOLD  = 2,
    IDLE  = 3
};

// Telemetry payload decoded from binary SECS-II S6F11 packet
struct TelemetryFrame {
    uint16_t tool_index       = 0;     // 0..9
    char     tool_id[16]      = {};    // e.g. "ETCH-01"
    char     tool_type[16]    = {};    // e.g. "DRY_ETCH" / "EUV_LITHO"
    char     lot_id[16]       = {};    // e.g. "LOT-2611-A"
    uint32_t wafer_id         = 1;
    uint8_t  die_x            = 0;     // 0..24
    uint8_t  die_y            = 0;     // 0..24
    uint64_t timestamp_ms     = 0;
    float    temperature_c    = 0.0f;  // Target ~ 65.0 C (Etch) or 22.0 C (Litho)
    float    pressure_mtorr   = 0.0f;  // Target ~ 120.0 mTorr
    float    rf_power_w       = 0.0f;  // Target ~ 850.0 W
    float    target_temp_c    = 65.0f;
    float    target_press     = 120.0f;
    float    target_rf_w      = 850.0f;
    uint8_t  tool_state       = 0;     // ToolState
    uint8_t  aoi_has_defect   = 0;     // 0 = clean, 1 = particle/scratch/bridge
    std::array<uint8_t, AOI_PATCH_BYTES> aoi_patch{}; // 32x32 8-bit grayscale
};

// Host Command payload encoded into binary SECS-II S2F41 packet
struct HostCommand {
    uint16_t    tool_index = 0;
    CommandCode code       = CommandCode::LOT_HOLD;
    float       param1     = 0.0f; // e.g., target temperature
    float       param2     = 0.0f; // e.g., target pressure
    float       param3     = 0.0f; // e.g., target RF power
};

// --- Bitwise Big-Endian Encoding / Decoding Helpers (SECS-II Network Byte Order) ---

inline void write_u16_be(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

inline void write_u32_be(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

inline void write_u64_be(std::vector<uint8_t>& buf, uint64_t v) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        buf.push_back(static_cast<uint8_t>((v >> shift) & 0xFF));
    }
}

inline void write_f32_be(std::vector<uint8_t>& buf, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    write_u32_be(buf, bits);
}

inline uint16_t read_u16_be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t read_u32_be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
            static_cast<uint32_t>(p[3]);
}

inline uint64_t read_u64_be(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

inline float read_f32_be(const uint8_t* p) {
    uint32_t bits = read_u32_be(p);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline void write_fixed_str(std::vector<uint8_t>& buf, const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        char c = str[i];
        buf.push_back(static_cast<uint8_t>(c));
        if (c == '\0') {
            for (size_t j = i + 1; j < len; ++j) buf.push_back(0);
            return;
        }
    }
}

inline void read_fixed_str(const uint8_t* p, char* out, size_t len) {
    std::memcpy(out, p, len);
    out[len - 1] = '\0';
}

// Encode TelemetryFrame into HSMS + SECS-II S6F11 binary packet
// Wire format:
//   [0..3]   uint32_be total_body_len (10-byte HSMS header + payload)
//   [4..5]   uint16_be session_id
//   [6]      stream (bit7=W-bit=0, bits0..6=6)
//   [7]      function (11)
//   [8]      ptype (0)
//   [9]      stype (0)
//   [10..13] uint32_be system_bytes
//   [14..]   SECS-II binary telemetry body + AOI patch
inline std::vector<uint8_t> encode_s6f11(const TelemetryFrame& f, uint32_t system_bytes) {
    std::vector<uint8_t> body;
    body.reserve(10 + 96 + AOI_PATCH_BYTES);

    // 10-byte HSMS header
    write_u16_be(body, static_cast<uint16_t>(HSMS_MAGIC_SESSION_BASE + f.tool_index));
    body.push_back(STREAM_DATA_COLLECTION & 0x7F); // S6
    body.push_back(FUNC_EVENT_REPORT);             // F11
    body.push_back(0x00);                          // PType: SECS-II
    body.push_back(STYPE_DATA_MSG);                // SType: Data
    write_u32_be(body, system_bytes);

    // Payload (binary packed)
    write_u16_be(body, f.tool_index);
    write_fixed_str(body, f.tool_id, sizeof(f.tool_id));
    write_fixed_str(body, f.tool_type, sizeof(f.tool_type));
    write_fixed_str(body, f.lot_id, sizeof(f.lot_id));
    write_u32_be(body, f.wafer_id);
    body.push_back(f.die_x);
    body.push_back(f.die_y);
    write_u64_be(body, f.timestamp_ms);
    write_f32_be(body, f.temperature_c);
    write_f32_be(body, f.pressure_mtorr);
    write_f32_be(body, f.rf_power_w);
    write_f32_be(body, f.target_temp_c);
    write_f32_be(body, f.target_press);
    write_f32_be(body, f.target_rf_w);
    body.push_back(f.tool_state);
    body.push_back(f.aoi_has_defect);
    body.insert(body.end(), f.aoi_patch.begin(), f.aoi_patch.end());

    std::vector<uint8_t> packet;
    packet.reserve(4 + body.size());
    write_u32_be(packet, static_cast<uint32_t>(body.size()));
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
}

// Decode HSMS body (excluding 4-byte length prefix) into TelemetryFrame
inline bool decode_s6f11_body(const uint8_t* body, size_t len, TelemetryFrame& out) {
    constexpr size_t kMinBodySize = 10 + 2 + 16 + 16 + 16 + 4 + 2 + 8 + 24 + 2 + AOI_PATCH_BYTES;
    if (len < kMinBodySize) return false;

    uint8_t stream = body[2] & 0x7F;
    uint8_t func   = body[3];
    if (stream != STREAM_DATA_COLLECTION || func != FUNC_EVENT_REPORT) return false;

    const uint8_t* p = body + 10;
    out.tool_index = read_u16_be(p); p += 2;
    read_fixed_str(p, out.tool_id, sizeof(out.tool_id)); p += sizeof(out.tool_id);
    read_fixed_str(p, out.tool_type, sizeof(out.tool_type)); p += sizeof(out.tool_type);
    read_fixed_str(p, out.lot_id, sizeof(out.lot_id)); p += sizeof(out.lot_id);
    out.wafer_id = read_u32_be(p); p += 4;
    out.die_x = *p++;
    out.die_y = *p++;
    out.timestamp_ms   = read_u64_be(p); p += 8;
    out.temperature_c  = read_f32_be(p); p += 4;
    out.pressure_mtorr = read_f32_be(p); p += 4;
    out.rf_power_w     = read_f32_be(p); p += 4;
    out.target_temp_c  = read_f32_be(p); p += 4;
    out.target_press   = read_f32_be(p); p += 4;
    out.target_rf_w    = read_f32_be(p); p += 4;
    out.tool_state     = *p++;
    out.aoi_has_defect = *p++;
    std::memcpy(out.aoi_patch.data(), p, AOI_PATCH_BYTES);
    return true;
}

// Encode HostCommand into HSMS + SECS-II S2F41 binary packet
inline std::vector<uint8_t> encode_s2f41(const HostCommand& cmd, uint32_t system_bytes) {
    std::vector<uint8_t> body;
    body.reserve(10 + 15);

    write_u16_be(body, static_cast<uint16_t>(HSMS_MAGIC_SESSION_BASE + cmd.tool_index));
    body.push_back(0x80 | (STREAM_HOST_COMMAND & 0x7F)); // S2 with W-bit=1
    body.push_back(FUNC_HOST_CMD_SEND);                 // F41
    body.push_back(0x00);
    body.push_back(STYPE_DATA_MSG);
    write_u32_be(body, system_bytes);

    write_u16_be(body, cmd.tool_index);
    body.push_back(static_cast<uint8_t>(cmd.code));
    write_f32_be(body, cmd.param1);
    write_f32_be(body, cmd.param2);
    write_f32_be(body, cmd.param3);

    std::vector<uint8_t> packet;
    packet.reserve(4 + body.size());
    write_u32_be(packet, static_cast<uint32_t>(body.size()));
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
}

inline bool decode_s2f41_body(const uint8_t* body, size_t len, HostCommand& out) {
    if (len < 10 + 15) return false;
    uint8_t stream = body[2] & 0x7F;
    uint8_t func   = body[3];
    if (stream != STREAM_HOST_COMMAND || func != FUNC_HOST_CMD_SEND) return false;

    const uint8_t* p = body + 10;
    out.tool_index = read_u16_be(p); p += 2;
    out.code       = static_cast<CommandCode>(*p++);
    out.param1     = read_f32_be(p); p += 4;
    out.param2     = read_f32_be(p); p += 4;
    out.param3     = read_f32_be(p);
    return true;
}

} // namespace secs
