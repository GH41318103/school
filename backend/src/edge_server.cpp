#include "fdc_engine.hpp"
#include "protocol.hpp"
#include "ring_buffer.hpp"
#include "ws_http_server.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace {

std::atomic<bool> g_running{true};

void signal_handler(int) {
    g_running = false;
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

bool send_all_tcp(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int r = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

// Lightweight JSON value extractors for REST / WS command payloads
std::string extract_json_str(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    auto kpos = json.find(pat);
    if (kpos == std::string::npos) return "";
    auto colon = json.find(':', kpos + pat.size());
    if (colon == std::string::npos) return "";
    auto q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return "";
    auto q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

double extract_json_num(const std::string& json, const std::string& key, double fallback = 0.0) {
    const std::string pat = "\"" + key + "\"";
    auto kpos = json.find(pat);
    if (kpos == std::string::npos) return fallback;
    auto colon = json.find(':', kpos + pat.size());
    if (colon == std::string::npos) return fallback;
    size_t pos = colon + 1;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size()) return fallback;
    return std::strtod(json.c_str() + pos, nullptr);
}

} // namespace

class EquipmentLinkManager {
public:
    void set_socket(SOCKET s) {
        std::lock_guard<std::mutex> lock(mu_);
        equip_sock_ = s;
    }

    void clear_socket(SOCKET s) {
        std::lock_guard<std::mutex> lock(mu_);
        if (equip_sock_ == s) equip_sock_ = INVALID_SOCKET;
    }

    bool send_host_command(const secs::HostCommand& cmd) {
        std::lock_guard<std::mutex> lock(mu_);
        if (equip_sock_ == INVALID_SOCKET) return false;
        auto pkt = secs::encode_s2f41(cmd, sys_bytes_++);
        return send_all_tcp(equip_sock_, pkt.data(), pkt.size());
    }

private:
    std::mutex mu_;
    SOCKET equip_sock_ = INVALID_SOCKET;
    uint32_t sys_bytes_ = 1;
};

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    uint16_t tcp_port = 9000;
    uint16_t web_port = 8080;
    bool explicit_web_port = false;
    if (argc >= 2) {
        web_port = static_cast<uint16_t>(std::atoi(argv[1]));
        explicit_web_port = true;
    }
    if (argc >= 3) {
        tcp_port = static_cast<uint16_t>(std::atoi(argv[2]));
    }

    // Resolve frontend/ and snapshots/ relative to executable or current directory
    auto dir_exists = [](const std::string& p) -> bool {
        struct _stat st {};
        return _stat(p.c_str(), &st) == 0 && (st.st_mode & _S_IFDIR) != 0;
    };

    std::string web_root = "frontend";
    std::string snap_dir = "snapshots";
    if (!dir_exists(web_root) && argc > 0 && argv[0]) {
        std::string exe_path = argv[0];
        auto slash1 = exe_path.find_last_of("\\/");
        if (slash1 != std::string::npos) {
            std::string bin_dir = exe_path.substr(0, slash1);
            auto slash2 = bin_dir.find_last_of("\\/");
            std::string base_dir = (slash2 != std::string::npos) ? bin_dir.substr(0, slash2) : ".";
            std::string candidate = base_dir + "/frontend";
            if (dir_exists(candidate)) {
                web_root = candidate;
                snap_dir = base_dir + "/snapshots";
            }
        }
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[EdgeCore] WSAStartup failed\n";
        return 1;
    }

    auto ring_buf_ptr = std::make_unique<edge::LockFreeRingBuffer<secs::TelemetryFrame, 4096>>();
    auto& ring_buf = *ring_buf_ptr;
    auto fdc_ptr = std::make_unique<edge::FdcEngine>(snap_dir);
    auto& fdc = *fdc_ptr;
    EquipmentLinkManager equip_mgr;
    std::unique_ptr<edge::WsHttpServer> web_server;

    auto handle_operator_cmd = [&](const std::string& json_body) -> std::string {
        const std::string action = extract_json_str(json_body, "action");
        const uint16_t tool_idx  = static_cast<uint16_t>(extract_json_num(json_body, "tool_index", 0));

        if (action == "ACK_ALARM") {
            const uint64_t sid = static_cast<uint64_t>(extract_json_num(json_body, "snapshot_id", 0));
            bool ok = fdc.acknowledge_alarm(sid);
            return ok ? "{\"ok\":true,\"action\":\"ACK_ALARM\"}"
                      : "{\"ok\":false,\"error\":\"snapshot not found\"}";
        }
        if (action == "RELEASE_HOLD") {
            fdc.release_tool_hold(tool_idx);
            secs::HostCommand cmd{tool_idx, secs::CommandCode::LOT_RELEASE, 0, 0, 0};
            equip_mgr.send_host_command(cmd);
            return "{\"ok\":true,\"action\":\"RELEASE_HOLD\"}";
        }
        if (action == "LOT_HOLD") {
            secs::HostCommand cmd{tool_idx, secs::CommandCode::LOT_HOLD, 0, 0, 0};
            equip_mgr.send_host_command(cmd);
            return "{\"ok\":true,\"action\":\"LOT_HOLD\"}";
        }
        if (action == "SET_RECIPE") {
            float t = static_cast<float>(extract_json_num(json_body, "temp", 65.0));
            float p = static_cast<float>(extract_json_num(json_body, "press", 120.0));
            float r = static_cast<float>(extract_json_num(json_body, "rf", 850.0));
            secs::HostCommand cmd{tool_idx, secs::CommandCode::SET_RECIPE, t, p, r};
            equip_mgr.send_host_command(cmd);
            return "{\"ok\":true,\"action\":\"SET_RECIPE\"}";
        }
        if (action == "INJECT_DRIFT") {
            secs::HostCommand cmd{tool_idx, secs::CommandCode::INJECT_DRIFT, 0, 0, 0};
            equip_mgr.send_host_command(cmd);
            return "{\"ok\":true,\"action\":\"INJECT_DRIFT\"}";
        }
        if (action == "INJECT_SPIKE") {
            secs::HostCommand cmd{tool_idx, secs::CommandCode::INJECT_SPIKE, 0, 0, 0};
            equip_mgr.send_host_command(cmd);
            return "{\"ok\":true,\"action\":\"INJECT_SPIKE\"}";
        }
        return "{\"ok\":false,\"error\":\"unknown action\"}";
    };

    const uint16_t max_try_port = explicit_web_port ? web_port : static_cast<uint16_t>(web_port + 10);
    bool web_started = false;
    for (uint16_t p = web_port; p <= max_try_port; ++p) {
        auto srv = std::make_unique<edge::WsHttpServer>(p, web_root);
        srv->set_http_handler([&](const std::string& method,
                                  const std::string& path,
                                  const std::string& body) -> edge::HttpResponse {
            edge::HttpResponse resp;
            if (method == "GET" && path == "/api/status") {
                resp.body = fdc.build_status_json(ring_buf.approx_size(), ring_buf.dropped_count());
                return resp;
            }
            if (method == "GET" && path.rfind("/api/wafer/", 0) == 0) {
                uint16_t tid = static_cast<uint16_t>(std::strtoul(path.substr(11).c_str(), nullptr, 10));
                resp.body = fdc.build_wafer_map_json(tid);
                return resp;
            }
            if (method == "GET" && path.rfind("/api/snapshot/", 0) == 0) {
                uint64_t sid = static_cast<uint64_t>(std::strtoull(path.substr(14).c_str(), nullptr, 10));
                resp.body = fdc.build_snapshot_json(sid);
                return resp;
            }
            if (method == "POST" && path == "/api/command") {
                resp.body = handle_operator_cmd(body);
                return resp;
            }
            resp.status_code = 404;
            resp.status_text = "Not Found";
            resp.body        = "{\"error\":\"unknown endpoint\"}";
            return resp;
        });
        srv->set_ws_handler([&](const std::string& msg) {
            handle_operator_cmd(msg);
        });
        if (srv->start()) {
            web_port = p;
            web_server = std::move(srv);
            web_started = true;
            break;
        }
        std::cout << "[EdgeCore] Port " << p << " is already in use, trying next port...\n";
    }

    if (!web_started) {
        std::cerr << "[EdgeCore] Failed to bind WebSocket/HTTP server port.\n";
        WSACleanup();
        return 1;
    }

    // TCP SECS/GEM Ingestion Listener
    SOCKET tcp_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int opt = 1;
    setsockopt(tcp_listen, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in tcp_addr{};
    tcp_addr.sin_family      = AF_INET;
    tcp_addr.sin_addr.s_addr = INADDR_ANY;
    tcp_addr.sin_port        = htons(tcp_port);

    if (bind(tcp_listen, reinterpret_cast<sockaddr*>(&tcp_addr), sizeof(tcp_addr)) == SOCKET_ERROR ||
        listen(tcp_listen, SOMAXCONN) == SOCKET_ERROR) {
        std::cerr << "[EdgeCore] Failed to bind SECS/GEM TCP port " << tcp_port << "\n";
        web_server->stop();
        WSACleanup();
        return 1;
    }

    std::cout << "=================================================================\n"
              << "  Edge FDC & Real-time War Room - C++ Edge Core Server\n"
              << "  SECS/GEM HSMS TCP Gateway : 0.0.0.0:" << tcp_port << "\n"
              << "  War Room Web UI & WS/REST : http://localhost:" << web_port << "\n"
              << "  Web Root                  : " << web_root << "\n"
              << "  AOI Anomaly Snapshots     : " << snap_dir << "\n"
              << "=================================================================\n";

    // Worker Thread 1: Lock-Free Ring Buffer Consumer -> <10ms FDC Evaluation -> Auto Lot Hold
    std::thread fdc_thread([&]() {
        secs::TelemetryFrame frame;
        while (g_running) {
            bool any = false;
            while (ring_buf.try_pop(frame)) {
                any = true;
                auto decision = fdc.process_frame(frame);
                if (decision.trigger_hold) {
                    secs::HostCommand hold_cmd{frame.tool_index, secs::CommandCode::LOT_HOLD, 0, 0, 0};
                    equip_mgr.send_host_command(hold_cmd);
                    std::cout << "[FDC <10ms AUTO-HOLD] Tool=" << frame.tool_id
                              << " Z=" << decision.max_z_score
                              << " Latency=" << decision.fdc_latency_us << " us"
                              << " Reason=" << decision.reason << "\n";
                }
            }
            if (!any) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    });

    // Worker Thread 2: Downsampled WebSocket Broadcaster (every 200ms = 5Hz crisp UI update)
    std::thread ws_push_thread([&]() {
        while (g_running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (web_server->ws_client_count() > 0) {
                std::string payload = fdc.build_telemetry_json(ring_buf.approx_size(),
                                                               ring_buf.dropped_count());
                web_server->broadcast_ws(payload);
            }
        }
    });

    // Main Thread: Accept SECS/GEM Equipment connections and decode binary frames into RingBuffer
    while (g_running) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(tcp_listen, &fds);
        timeval tv{0, 250000};
        int ready = select(0, &fds, nullptr, nullptr, &tv);
        if (ready <= 0) continue;

        sockaddr_in cli{};
        int clen = sizeof(cli);
        SOCKET equip = accept(tcp_listen, reinterpret_cast<sockaddr*>(&cli), &clen);
        if (equip == INVALID_SOCKET) continue;

        std::cout << "[SECS/GEM] Equipment stream connected.\n";
        equip_mgr.set_socket(equip);

        std::thread([&, equip]() {
            std::vector<uint8_t> body;
            while (g_running) {
                uint8_t len_be[4];
                if (!recv_exact_tcp(equip, len_be, 4)) break;
                uint32_t body_len = secs::read_u32_be(len_be);
                if (body_len < 10 || body_len > 1048576) break;

                body.resize(body_len);
                if (!recv_exact_tcp(equip, body.data(), body_len)) break;

                secs::TelemetryFrame frame{};
                if (secs::decode_s6f11_body(body.data(), body.size(), frame)) {
                    ring_buf.try_push(frame);
                }
            }
            equip_mgr.clear_socket(equip);
            closesocket(equip);
            std::cout << "[SECS/GEM] Equipment stream disconnected.\n";
        }).detach();
    }

    closesocket(tcp_listen);
    fdc_thread.join();
    ws_push_thread.join();
    web_server->stop();
    WSACleanup();
    return 0;
}
