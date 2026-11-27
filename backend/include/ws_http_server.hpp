#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>

namespace edge {

struct HttpResponse {
    int         status_code = 200;
    std::string status_text = "OK";
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
};

using HttpRouteHandler = std::function<HttpResponse(const std::string& method,
                                                    const std::string& path,
                                                    const std::string& body)>;

using WsMessageHandler = std::function<void(const std::string& message)>;

class WsHttpServer {
public:
    WsHttpServer(uint16_t port, std::string web_root);
    ~WsHttpServer();

    void set_http_handler(HttpRouteHandler handler);
    void set_ws_handler(WsMessageHandler handler);

    bool start();
    void stop();

    void broadcast_ws(const std::string& text_payload);
    size_t ws_client_count() const;

private:
    void accept_loop();
    void handle_client(SOCKET client_sock);
    void handle_ws_loop(SOCKET client_sock);

    bool serve_static_file(const std::string& url_path, HttpResponse& out) const;
    static void send_http_response(SOCKET sock, const HttpResponse& resp);
    static bool send_all(SOCKET sock, const char* data, size_t len);
    static bool send_ws_frame(SOCKET sock, uint8_t opcode, const std::string& payload);

    uint16_t          port_;
    std::string       web_root_;
    SOCKET            listen_sock_ = INVALID_SOCKET;
    std::atomic<bool> running_{false};
    std::thread       accept_thread_;

    HttpRouteHandler  http_handler_;
    WsMessageHandler  ws_handler_;

    mutable std::mutex ws_mutex_;
    std::vector<SOCKET> ws_clients_;
};

} // namespace edge
