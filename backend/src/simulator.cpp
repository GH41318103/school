#include "protocol.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace {

std::atomic<bool> g_running{true};

void signal_handler(int) {
    g_running = false;
}

bool is_valid_die(int x, int y) {
    const double cx = 12.0;
    const double cy = 12.0;
    const double dx = x - cx;
    const double dy = y - cy;
    return (dx * dx + dy * dy) <= (cx * cx + 1.5);
}

struct SimTool {
    uint16_t index = 0;
    std::string id;
    std::string type;
    std::string lot_id;
    uint32_t wafer_id = 101;
    int die_idx = 0;

    float target_temp  = 65.0f;
    float target_press = 120.0f;
    float target_rf    = 850.0f;

    float drift_temp   = 0.0f;
    float drift_press  = 0.0f;
    float drift_rf     = 0.0f;

    bool  drifting     = false;
    int   spike_ticks  = 0;
    bool  held         = false;
};

void generate_aoi_patch(std::array<uint8_t, secs::AOI_PATCH_BYTES>& patch,
                        bool inject_defect,
                        int defect_kind,
                        std::mt19937& rng) {
    std::normal_distribution<float> noise(0.0f, 5.0f);
    for (size_t y = 0; y < secs::AOI_PATCH_DIM; ++y) {
        for (size_t x = 0; x < secs::AOI_PATCH_DIM; ++x) {
            // Normal wafer die circuit grid background pattern
            float base = ((x % 6 == 0) || (y % 6 == 0)) ? 132.0f : 96.0f;
            float val  = base + noise(rng);

            if (inject_defect) {
                if (defect_kind == 0) {
                    // Particle contamination blob near center
                    float dx = static_cast<float>(x) - 16.0f;
                    float dy = static_cast<float>(y) - 15.0f;
                    float r2 = dx * dx + dy * dy;
                    if (r2 < 24.0f) val = 235.0f - r2 * 2.5f + noise(rng);
                } else if (defect_kind == 1) {
                    // Micro-scratch diagonal line
                    if (std::abs(static_cast<int>(x) - static_cast<int>(y)) <= 1 && x >= 5 && x <= 26) {
                        val = 242.0f + noise(rng);
                    }
                } else {
                    // Etch residue dark patch
                    float dx = static_cast<float>(x) - 19.0f;
                    float dy = static_cast<float>(y) - 12.0f;
                    if (dx * dx + dy * dy < 32.0f) val = 24.0f + noise(rng);
                }
            }

            int clamped = static_cast<int>(std::max(0.0f, std::min(255.0f, val)));
            patch[y * secs::AOI_PATCH_DIM + x] = static_cast<uint8_t>(clamped);
        }
    }
}

bool send_all_tcp(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int r = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

bool recv_exact_tcp(SOCKET s, uint8_t* dst, size_t len) {
    size_t got = 0;
    while (got < len && g_running) {
        int r = recv(s, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return got == len;
}

} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::string host = "127.0.0.1";
    uint16_t port    = 9000;
    if (argc >= 2) host = argv[1];
    if (argc >= 3) port = static_cast<uint16_t>(std::atoi(argv[2]));

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[Simulator] WSAStartup failed\n";
        return 1;
    }

    // Precompute valid dies on 25x25 300mm wafer map
    std::vector<std::pair<uint8_t, uint8_t>> valid_dies;
    for (int y = 0; y < 25; ++y) {
        for (int x = 0; x < 25; ++x) {
            if (is_valid_die(x, y)) valid_dies.emplace_back(static_cast<uint8_t>(x), static_cast<uint8_t>(y));
        }
    }

    std::array<SimTool, 10> tools;
    std::mutex tools_mu;
    for (uint16_t i = 0; i < 10; ++i) {
        char id_buf[16], lot_buf[16];
        if (i < 5) {
            std::snprintf(id_buf, sizeof(id_buf), "ETCH-%02u", i + 1);
            tools[i].type = "DRY_ETCH";
            tools[i].target_temp  = 65.0f + (i % 2) * 1.5f;
            tools[i].target_press = 120.0f;
            tools[i].target_rf    = 850.0f;
        } else {
            std::snprintf(id_buf, sizeof(id_buf), "LITH-%02u", i - 4);
            tools[i].type = "EUV_LITHO";
            tools[i].target_temp  = 22.0f;
            tools[i].target_press = 45.0f;
            tools[i].target_rf    = 420.0f;
        }
        std::snprintf(lot_buf, sizeof(lot_buf), "LOT-2611-%c", 'A' + static_cast<char>(i));
        tools[i].index    = i;
        tools[i].id       = id_buf;
        tools[i].lot_id   = lot_buf;
        tools[i].wafer_id = 1001 + i;
        tools[i].die_idx  = static_cast<int>((i * 37) % valid_dies.size());
    }

    std::cout << "=================================================================\n"
              << "  Semiconductor Fab 10-Tool SECS/GEM Binary Simulator (C++)\n"
              << "  Target Edge Gateway: " << host << ":" << port << "\n"
              << "  Tools: ETCH-01..05 (Dry Etch), LITH-01..05 (EUV Litho)\n"
              << "=================================================================\n";

    std::mt19937 rng(20261127);
    std::normal_distribution<float> n_temp(0.0f, 0.22f);
    std::normal_distribution<float> n_press(0.0f, 0.75f);
    std::normal_distribution<float> n_rf(0.0f, 2.80f);
    std::uniform_int_distribution<int> fault_pick(0, 999);

    uint32_t sys_bytes = 1;

    while (g_running) {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port   = htons(port);
        inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            std::cout << "[Simulator] Waiting for Edge Server at " << host << ":" << port << "...\n";
            closesocket(sock);
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        std::cout << "[Simulator] Connected to Edge Server. Streaming SECS-II S6F11 binary packets.\n";
        std::atomic<bool> conn_alive{true};

        // Listener thread for S2F41 Host Commands (Auto Lot Hold, Release, Recipe, Fault Injection)
        std::thread cmd_listener([&]() {
            std::vector<uint8_t> body;
            while (g_running && conn_alive) {
                uint8_t len_be[4];
                if (!recv_exact_tcp(sock, len_be, 4)) break;
                uint32_t body_len = secs::read_u32_be(len_be);
                if (body_len < 10 || body_len > 65536) break;
                body.resize(body_len);
                if (!recv_exact_tcp(sock, body.data(), body_len)) break;

                secs::HostCommand cmd{};
                if (secs::decode_s2f41_body(body.data(), body.size(), cmd) && cmd.tool_index < 10) {
                    std::lock_guard<std::mutex> lock(tools_mu);
                    auto& t = tools[cmd.tool_index];
                    switch (cmd.code) {
                        case secs::CommandCode::LOT_HOLD:
                            t.held = true;
                            std::cout << "[S2F41 <- Edge] LOT_HOLD received for " << t.id << "\n";
                            break;
                        case secs::CommandCode::LOT_RELEASE:
                            t.held        = false;
                            t.drifting    = false;
                            t.spike_ticks = 0;
                            t.drift_temp  = 0.0f;
                            t.drift_press = 0.0f;
                            t.drift_rf    = 0.0f;
                            std::cout << "[S2F41 <- Edge] LOT_RELEASE received for " << t.id << "\n";
                            break;
                        case secs::CommandCode::SET_RECIPE:
                            t.target_temp  = cmd.param1;
                            t.target_press = cmd.param2;
                            t.target_rf    = cmd.param3;
                            std::cout << "[S2F41 <- Edge] SET_RECIPE for " << t.id
                                      << " T=" << cmd.param1 << " P=" << cmd.param2 << " RF=" << cmd.param3 << "\n";
                            break;
                        case secs::CommandCode::INJECT_DRIFT:
                            t.drifting = true;
                            std::cout << "[S2F41 <- UI] Triggered gradual drift on " << t.id << "\n";
                            break;
                        case secs::CommandCode::INJECT_SPIKE:
                            t.spike_ticks = 3;
                            std::cout << "[S2F41 <- UI] Triggered sudden spike on " << t.id << "\n";
                            break;
                        default:
                            break;
                    }
                }
            }
            conn_alive = false;
        });

        // Streaming loop: 10 tools @ 5Hz (200ms cycle = 50 SECS-II binary frames/sec)
        while (g_running && conn_alive) {
            const auto now_ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());

            {
                std::lock_guard<std::mutex> lock(tools_mu);
                for (auto& t : tools) {
                    secs::TelemetryFrame f{};
                    f.tool_index = t.index;
                    std::snprintf(f.tool_id, sizeof(f.tool_id), "%s", t.id.c_str());
                    std::snprintf(f.tool_type, sizeof(f.tool_type), "%s", t.type.c_str());
                    std::snprintf(f.lot_id, sizeof(f.lot_id), "%s", t.lot_id.c_str());
                    f.wafer_id     = t.wafer_id;
                    f.timestamp_ms = now_ms;
                    f.target_temp_c = t.target_temp;
                    f.target_press  = t.target_press;
                    f.target_rf_w   = t.target_rf;

                    const auto die = valid_dies[static_cast<size_t>(t.die_idx)];
                    f.die_x = die.first;
                    f.die_y = die.second;

                    if (t.held) {
                        f.tool_state     = static_cast<uint8_t>(secs::ToolState::HOLD);
                        f.temperature_c  = t.target_temp + t.drift_temp * 0.5f + n_temp(rng) * 0.3f;
                        f.pressure_mtorr = t.target_press + t.drift_press * 0.5f + n_press(rng) * 0.3f;
                        f.rf_power_w     = 0.0f; // RF interlock off during Lot Hold
                        f.aoi_has_defect = 0;
                        generate_aoi_patch(f.aoi_patch, false, 0, rng);
                    } else {
                        // Advance die on wafer
                        t.die_idx++;
                        if (t.die_idx >= static_cast<int>(valid_dies.size())) {
                            t.die_idx = 0;
                            t.wafer_id++;
                        }

                        // Occasional realistic random anomaly injection (~0.35% per tick)
                        int roll = fault_pick(rng);
                        if (roll == 1 && !t.drifting) {
                            t.drifting = true;
                        } else if (roll == 2 && t.spike_ticks == 0) {
                            t.spike_ticks = 2;
                        }

                        if (t.drifting) {
                            t.drift_temp  += 0.14f;
                            t.drift_press += 0.48f;
                        }

                        float spike_t = 0.0f, spike_p = 0.0f, spike_rf = 0.0f;
                        bool aoi_defect = false;
                        if (t.spike_ticks > 0) {
                            spike_t  = 4.8f;
                            spike_rf = 52.0f;
                            aoi_defect = true;
                            t.spike_ticks--;
                        } else if (t.drift_temp > 1.8f) {
                            aoi_defect = true;
                        } else if (roll == 3 || roll == 4) {
                            aoi_defect = true; // Isolated optical AOI die defect
                        }

                        f.temperature_c  = t.target_temp + t.drift_temp + spike_t + n_temp(rng);
                        f.pressure_mtorr = t.target_press + t.drift_press + spike_p + n_press(rng);
                        f.rf_power_w     = t.target_rf + t.drift_rf + spike_rf + n_rf(rng);
                        f.tool_state     = (t.drift_temp > 1.1f)
                                               ? static_cast<uint8_t>(secs::ToolState::WARN)
                                               : static_cast<uint8_t>(secs::ToolState::RUN);
                        f.aoi_has_defect = aoi_defect ? 1 : 0;
                        generate_aoi_patch(f.aoi_patch, aoi_defect, static_cast<int>(roll % 3), rng);
                    }

                    auto pkt = secs::encode_s6f11(f, sys_bytes++);
                    if (!send_all_tcp(sock, pkt.data(), pkt.size())) {
                        conn_alive = false;
                        break;
                    }
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        closesocket(sock);
        if (cmd_listener.joinable()) cmd_listener.join();
    }

    WSACleanup();
    return 0;
}
