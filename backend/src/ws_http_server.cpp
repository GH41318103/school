#include "ws_http_server.hpp"

#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>

namespace edge {

namespace {

// Minimal self-contained SHA-1 + Base64 for RFC 6455 WebSocket handshake
struct Sha1 {
    uint32_t state[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint64_t count    = 0;
    uint8_t  buffer[64]{};

    static uint32_t rol(uint32_t value, unsigned int bits) {
        return (value << bits) | (value >> (32 - bits));
    }

    void transform(const uint8_t block[64]) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                    static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            uint32_t temp = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = temp;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
    }

    void update(const uint8_t* data, size_t len) {
        size_t idx = static_cast<size_t>(count % 64);
        count += len;
        size_t i = 0;
        if (idx + len >= 64) {
            std::memcpy(&buffer[idx], data, 64 - idx);
            transform(buffer);
            i = 64 - idx;
            while (i + 63 < len) {
                transform(&data[i]);
                i += 64;
            }
            idx = 0;
        }
        std::memcpy(&buffer[idx], &data[i], len - i);
    }

    std::array<uint8_t, 20> final_digest() {
        uint64_t total_bits = count * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0x00;
        while ((count % 64) != 56) {
            update(&zero, 1);
        }
        uint8_t len_be[8];
        for (int i = 0; i < 8; ++i) {
            len_be[i] = static_cast<uint8_t>((total_bits >> ((7 - i) * 8)) & 0xFF);
        }
        update(len_be, 8);

        std::array<uint8_t, 20> out{};
        for (int i = 0; i < 5; ++i) {
            out[i * 4 + 0] = static_cast<uint8_t>((state[i] >> 24) & 0xFF);
            out[i * 4 + 1] = static_cast<uint8_t>((state[i] >> 16) & 0xFF);
            out[i * 4 + 2] = static_cast<uint8_t>((state[i] >> 8) & 0xFF);
            out[i * 4 + 3] = static_cast<uint8_t>(state[i] & 0xFF);
        }
        return out;
    }
};

std::string base64_encode(const uint8_t* data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 0x3F] : '=');
    }
    return out;
}

std::string compute_ws_accept(const std::string& client_key) {
    const std::string combined = client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    Sha1 sha;
    sha.update(reinterpret_cast<const uint8_t*>(combined.data()), combined.size());
    auto digest = sha.final_digest();
    return base64_encode(digest.data(), digest.size());
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string guess_mime(const std::string& path) {
    if (path.size() >= 5 && path.substr(path.size() - 5) == ".html") return "text/html; charset=utf-8";
    if (path.size() >= 4 && path.substr(path.size() - 4) == ".css")  return "text/css; charset=utf-8";
    if (path.size() >= 3 && path.substr(path.size() - 3) == ".js")   return "application/javascript; charset=utf-8";
    if (path.size() >= 5 && path.substr(path.size() - 5) == ".json") return "application/json; charset=utf-8";
    if (path.size() >= 4 && path.substr(path.size() - 4) == ".svg")  return "image/svg+xml";
    if (path.size() >= 4 && path.substr(path.size() - 4) == ".png")  return "image/png";
    return "application/octet-stream";
}

bool recv_exact(SOCKET s, char* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int r = recv(s, buf + got, static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

} // namespace

WsHttpServer::WsHttpServer(uint16_t port, std::string web_root)
    : port_(port), web_root_(std::move(web_root)) {}

WsHttpServer::~WsHttpServer() {
    stop();
}

void WsHttpServer::set_http_handler(HttpRouteHandler handler) {
    http_handler_ = std::move(handler);
}

void WsHttpServer::set_ws_handler(WsMessageHandler handler) {
    ws_handler_ = std::move(handler);
}

bool WsHttpServer::start() {
    listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_sock_ == INVALID_SOCKET) return false;

    int opt = 1;
#ifdef _WIN32
    setsockopt(listen_sock_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&opt), sizeof(opt));
#else
    setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
#endif

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(port_);

    if (bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(listen_sock_);
        listen_sock_ = INVALID_SOCKET;
        return false;
    }

    if (listen(listen_sock_, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(listen_sock_);
        listen_sock_ = INVALID_SOCKET;
        return false;
    }

    running_ = true;
    accept_thread_ = std::thread(&WsHttpServer::accept_loop, this);
    return true;
}

void WsHttpServer::stop() {
    running_ = false;
    if (listen_sock_ != INVALID_SOCKET) {
        closesocket(listen_sock_);
        listen_sock_ = INVALID_SOCKET;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    std::lock_guard<std::mutex> lock(ws_mutex_);
    for (SOCKET s : ws_clients_) {
        closesocket(s);
    }
    ws_clients_.clear();
}

void WsHttpServer::accept_loop() {
    while (running_) {
        sockaddr_in cli{};
        int len = sizeof(cli);
        SOCKET client = accept(listen_sock_, reinterpret_cast<sockaddr*>(&cli), &len);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            continue;
        }
        std::thread(&WsHttpServer::handle_client, this, client).detach();
    }
}

bool WsHttpServer::send_all(SOCKET sock, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int r = send(sock, data + sent, static_cast<int>(len - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

void WsHttpServer::send_http_response(SOCKET sock, const HttpResponse& resp) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << resp.status_code << " " << resp.status_text << "\r\n"
        << "Content-Type: " << resp.content_type << "\r\n"
        << "Content-Length: " << resp.body.size() << "\r\n"
        << "Access-Control-Allow-Origin: *\r\n"
        << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        << "Access-Control-Allow-Headers: Content-Type\r\n"
        << "Cache-Control: no-cache\r\n"
        << "Connection: close\r\n\r\n";
    const std::string header_str = hdr.str();
    send_all(sock, header_str.data(), header_str.size());
    if (!resp.body.empty()) {
        send_all(sock, resp.body.data(), resp.body.size());
    }
}

bool WsHttpServer::serve_static_file(const std::string& url_path, HttpResponse& out) const {
    std::string rel = url_path;
    auto qpos = rel.find('?');
    if (qpos != std::string::npos) rel = rel.substr(0, qpos);
    if (rel == "/" || rel.empty()) rel = "/index.html";
    if (rel.find("..") != std::string::npos) return false;

    std::string full = web_root_;
    if (!full.empty() && full.back() != '/' && full.back() != '\\') full.push_back('/');
    full += rel.substr(1);

    struct _stat st {};
    if (_stat(full.c_str(), &st) != 0 || (st.st_mode & _S_IFREG) == 0) {
        return false;
    }

    std::ifstream ifs(full, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out.status_code  = 200;
    out.status_text  = "OK";
    out.content_type = guess_mime(full);
    out.body         = ss.str();
    return true;
}

void WsHttpServer::handle_client(SOCKET client_sock) {
    std::string raw_req;
    char buf[4096];
    size_t hdr_end = std::string::npos;

    while (raw_req.size() < 65536) {
        int r = recv(client_sock, buf, sizeof(buf), 0);
        if (r <= 0) {
            closesocket(client_sock);
            return;
        }
        raw_req.append(buf, static_cast<size_t>(r));
        hdr_end = raw_req.find("\r\n\r\n");
        if (hdr_end != std::string::npos) break;
    }

    if (hdr_end == std::string::npos) {
        closesocket(client_sock);
        return;
    }

    std::string header_block = raw_req.substr(0, hdr_end);
    std::string body         = raw_req.substr(hdr_end + 4);

    std::istringstream iss(header_block);
    std::string req_line;
    std::getline(iss, req_line);
    req_line = trim(req_line);

    std::istringstream rls(req_line);
    std::string method, path, version;
    rls >> method >> path >> version;

    std::string ws_key;
    bool is_ws_upgrade = false;
    size_t content_length = 0;

    std::string line;
    while (std::getline(iss, line)) {
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = to_lower(trim(line.substr(0, colon)));
        std::string val = trim(line.substr(colon + 1));
        if (key == "upgrade" && to_lower(val) == "websocket") {
            is_ws_upgrade = true;
        } else if (key == "sec-websocket-key") {
            ws_key = val;
        } else if (key == "content-length") {
            content_length = static_cast<size_t>(std::strtoul(val.c_str(), nullptr, 10));
        }
    }

    if (is_ws_upgrade && !ws_key.empty()) {
        const std::string accept_val = compute_ws_accept(ws_key);
        std::ostringstream hs;
        hs << "HTTP/1.1 101 Switching Protocols\r\n"
           << "Upgrade: websocket\r\n"
           << "Connection: Upgrade\r\n"
           << "Sec-WebSocket-Accept: " << accept_val << "\r\n\r\n";
        const std::string hs_str = hs.str();
        if (send_all(client_sock, hs_str.data(), hs_str.size())) {
            {
                std::lock_guard<std::mutex> lock(ws_mutex_);
                ws_clients_.push_back(client_sock);
            }
            handle_ws_loop(client_sock);
            {
                std::lock_guard<std::mutex> lock(ws_mutex_);
                ws_clients_.erase(
                    std::remove(ws_clients_.begin(), ws_clients_.end(), client_sock),
                    ws_clients_.end());
            }
        }
        closesocket(client_sock);
        return;
    }

    // Read remaining POST body if needed
    while (body.size() < content_length && body.size() < 1048576) {
        int r = recv(client_sock, buf, sizeof(buf), 0);
        if (r <= 0) break;
        body.append(buf, static_cast<size_t>(r));
    }
    if (body.size() > content_length && content_length > 0) {
        body.resize(content_length);
    }

    HttpResponse resp;
    if (method == "OPTIONS") {
        resp.status_code = 204;
        resp.status_text = "No Content";
        resp.body.clear();
    } else if (path.rfind("/api/", 0) == 0 && http_handler_) {
        resp = http_handler_(method, path, body);
    } else if (!serve_static_file(path, resp)) {
        resp.status_code  = 404;
        resp.status_text  = "Not Found";
        resp.content_type = "application/json; charset=utf-8";
        resp.body         = "{\"error\":\"not found\"}";
    }

    send_http_response(client_sock, resp);
    closesocket(client_sock);
}

void WsHttpServer::handle_ws_loop(SOCKET client_sock) {
    while (running_) {
        uint8_t hdr[2];
        if (!recv_exact(client_sock, reinterpret_cast<char*>(hdr), 2)) break;

        uint8_t opcode = hdr[0] & 0x0F;
        bool masked    = (hdr[1] & 0x80) != 0;
        uint64_t plen  = hdr[1] & 0x7F;

        if (plen == 126) {
            uint8_t ext[2];
            if (!recv_exact(client_sock, reinterpret_cast<char*>(ext), 2)) break;
            plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (!recv_exact(client_sock, reinterpret_cast<char*>(ext), 8)) break;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
        }

        if (plen > 1048576) break;

        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !recv_exact(client_sock, reinterpret_cast<char*>(mask), 4)) break;

        std::string payload(static_cast<size_t>(plen), '\0');
        if (plen > 0 && !recv_exact(client_sock, &payload[0], static_cast<size_t>(plen))) break;

        if (masked) {
            for (size_t i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<char>(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
            }
        }

        if (opcode == 0x8) {
            // Close frame
            break;
        } else if (opcode == 0x9) {
            // Ping -> Pong
            std::lock_guard<std::mutex> lock(ws_mutex_);
            send_ws_frame(client_sock, 0xA, payload);
        } else if (opcode == 0x1 && ws_handler_) {
            ws_handler_(payload);
        }
    }
}

bool WsHttpServer::send_ws_frame(SOCKET sock, uint8_t opcode, const std::string& payload) {
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 10);
    frame.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0F)));

    const size_t len = payload.size();
    if (len < 126) {
        frame.push_back(static_cast<uint8_t>(len));
    } else if (len <= 65535) {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    } else {
        frame.push_back(127);
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> shift) & 0xFF));
        }
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    return send_all(sock, reinterpret_cast<const char*>(frame.data()), frame.size());
}

void WsHttpServer::broadcast_ws(const std::string& text_payload) {
    std::lock_guard<std::mutex> lock(ws_mutex_);
    if (ws_clients_.empty()) return;

    std::vector<SOCKET> dead;
    for (SOCKET s : ws_clients_) {
        if (!send_ws_frame(s, 0x1, text_payload)) {
            dead.push_back(s);
        }
    }
    for (SOCKET d : dead) {
        closesocket(d);
        ws_clients_.erase(std::remove(ws_clients_.begin(), ws_clients_.end(), d), ws_clients_.end());
    }
}

size_t WsHttpServer::ws_client_count() const {
    std::lock_guard<std::mutex> lock(ws_mutex_);
    return ws_clients_.size();
}

} // namespace edge
