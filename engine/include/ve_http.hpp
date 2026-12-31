/* Lightweight multithreaded HTTP/1.1 server for the Application UI. */
#ifndef VE_HTTP_HPP
#define VE_HTTP_HPP

#include "ve_json.hpp"
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>

struct ve_engine;

namespace ve {

struct HttpRequest {
    std::string method, path, query, body, client_ip;
    std::map<std::string, std::string> headers;
    std::string param(const std::string &key, const std::string &def = "") const;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::vector<uint8_t> body;
    std::map<std::string, std::string> headers;
    static HttpResponse json(const Json &j, int status = 200);
    static HttpResponse text(const std::string &s, int status = 200);
    static HttpResponse bytes(const std::vector<uint8_t> &b, const std::string &ctype, int status = 200);
    static HttpResponse file(const std::string &path);
    static HttpResponse error(int code, const std::string &msg);
};

class HttpServer {
public:
    explicit HttpServer(ve_engine *engine, int port);
    ~HttpServer();
    bool start(std::string *err = nullptr);
    void stop();
    int port() const { return port_; }

private:
    void accept_loop();
    void handle_client(int fd);
    HttpResponse route(const HttpRequest &req);
    HttpResponse route_api(const HttpRequest &req);
    HttpResponse post_action(const HttpRequest &req);
    HttpResponse post_console(const HttpRequest &req);
    HttpResponse post_import(const HttpRequest &req);

    ve_engine *eng_;
    int port_, listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace ve
#endif
