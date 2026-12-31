#include "ve_http.hpp"
#include "ve_engine.hpp"
#include "ve_gpu.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace ve {

/* ---- HttpResponse helpers --------------------------------------------------- */
HttpResponse HttpResponse::json(const Json &j, int status) {
    HttpResponse r;
    r.status = status;
    r.content_type = "application/json; charset=utf-8";
    std::string s = j.dump();
    r.body.assign(s.begin(), s.end());
    return r;
}
HttpResponse HttpResponse::text(const std::string &s, int status) {
    HttpResponse r;
    r.status = status;
    r.content_type = "text/plain; charset=utf-8";
    r.body.assign(s.begin(), s.end());
    return r;
}
HttpResponse HttpResponse::bytes(const std::vector<uint8_t> &b, const std::string &ctype, int status) {
    HttpResponse r;
    r.status = status;
    r.content_type = ctype;
    r.body = b;
    return r;
}
HttpResponse HttpResponse::file(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return error(404, "not found: " + path);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string ext = fs::path(path).extension().string();
    std::string ctype = "application/octet-stream";
    if (ext == ".html") ctype = "text/html; charset=utf-8";
    else if (ext == ".css") ctype = "text/css; charset=utf-8";
    else if (ext == ".js") ctype = "application/javascript; charset=utf-8";
    else if (ext == ".json") ctype = "application/json; charset=utf-8";
    else if (ext == ".svg") ctype = "image/svg+xml";
    else if (ext == ".png") ctype = "image/png";
    else if (ext == ".jpg" || ext == ".jpeg") ctype = "image/jpeg";
    return bytes(data, ctype);
}
HttpResponse HttpResponse::error(int code, const std::string &msg) {
    Json j = Json::object();
    j["ok"] = false;
    j["error"] = msg;
    return json(j, code);
}

std::string HttpRequest::param(const std::string &key, const std::string &def) const {
    // query string "a=1&b=2"
    size_t i = 0;
    while (i < query.size()) {
        size_t amp = query.find('&', i);
        std::string pair = query.substr(i, amp == std::string::npos ? std::string::npos : amp - i);
        size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == key) {
            std::string v = pair.substr(eq + 1);
            std::string out;
            for (size_t k = 0; k < v.size(); ++k) {
                if (v[k] == '%' && k + 2 < v.size()) {
                    auto hex = [](char c) { return isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10); };
                    out += (char)(hex(v[k+1]) * 16 + hex(v[k+2]));
                    k += 2;
                } else if (v[k] == '+') out += ' ';
                else out += v[k];
            }
            return out;
        }
        if (amp == std::string::npos) break;
        i = amp + 1;
    }
    return def;
}

/* ---- Server ----------------------------------------------------------------- */
HttpServer::HttpServer(ve_engine *engine, int port) : eng_(engine), port_(port) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(std::string *err) {
    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) { if (err) *err = "socket() failed"; return false; }
    int one = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port_);
    if (bind(listen_fd_, (sockaddr *)&addr, sizeof(addr)) < 0) {
        if (err) *err = std::string("bind() failed: ") + strerror(errno);
        close(listen_fd_); listen_fd_ = -1;
        return false;
    }
    if (listen(listen_fd_, 64) < 0) {
        if (err) *err = "listen() failed";
        close(listen_fd_); listen_fd_ = -1;
        return false;
    }
    // Resolve actual port (port 0 = ephemeral)
    sockaddr_in bound{}; socklen_t blen = sizeof(bound);
    if (getsockname(listen_fd_, (sockaddr *)&bound, &blen) == 0)
        port_ = ntohs(bound.sin_port);
    running_ = true;
    thread_ = std::thread([this] { accept_loop(); });
    return true;
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    if (listen_fd_ >= 0) { shutdown(listen_fd_, SHUT_RDWR); close(listen_fd_); listen_fd_ = -1; }
    if (thread_.joinable()) thread_.join();
}

void HttpServer::accept_loop() {
    while (running_) {
        sockaddr_in cli{}; socklen_t clen = sizeof(cli);
        int fd = accept(listen_fd_, (sockaddr *)&cli, &clen);
        if (fd < 0) { if (running_) continue; break; }
        std::thread([this, fd] { handle_client(fd); }).detach();
    }
}

static std::string read_until(int fd, const std::string &delim, size_t max_bytes) {
    std::string buf;
    char chunk[4096];
    while (buf.size() < max_bytes) {
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        buf.append(chunk, (size_t)n);
        if (buf.find(delim) != std::string::npos) break;
    }
    return buf;
}

void HttpServer::handle_client(int fd) {
    std::string raw = read_until(fd, "\r\n\r\n", 1 << 20);
    if (raw.empty()) { close(fd); return; }
    HttpRequest req;
    // Request line
    size_t line_end = raw.find("\r\n");
    std::istringstream first(raw.substr(0, line_end));
    first >> req.method >> req.path >> req.body; // body unused here
    std::string target = req.path;
    size_t q = target.find('?');
    if (q != std::string::npos) {
        req.query = target.substr(q + 1);
        req.path = target.substr(0, q);
    }
    // Headers
    size_t pos = line_end + 2;
    size_t content_length = 0;
    while (pos < raw.size()) {
        size_t eol = raw.find("\r\n", pos);
        if (eol == std::string::npos) break;
        if (eol == pos) { pos += 2; break; } // blank line: end of headers
        std::string line = raw.substr(pos, eol - pos);
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string k = line.substr(0, colon), v = line.substr(colon + 1);
            std::transform(k.begin(), k.end(), k.begin(), ::tolower);
            v.erase(0, v.find_first_not_of(" \t"));
            req.headers[k] = v;
            if (k == "content-length") content_length = std::stoul(v);
        }
        pos = eol + 2;
    }
    // Body
    std::string body = raw.substr(pos);
    while (body.size() < content_length) {
        char chunk[4096];
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        body.append(chunk, (size_t)n);
    }
    req.body = body.substr(0, content_length);
    char ip[64] = {0};
    sockaddr_in cli{}; socklen_t clen = sizeof(cli);
    if (getpeername(fd, (sockaddr *)&cli, &clen) == 0)
        inet_ntop(AF_INET, &cli.sin_addr, ip, sizeof(ip));
    req.client_ip = ip;

    HttpResponse res = route(req);
    std::string head = "HTTP/1.1 " + std::to_string(res.status) + " OK\r\n" +
        "Content-Type: " + res.content_type + "\r\n" +
        "Content-Length: " + std::to_string(res.body.size()) + "\r\n" +
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
    send(fd, head.data(), head.size(), 0);
    if (!res.body.empty()) send(fd, res.body.data(), res.body.size(), 0);
    close(fd);
}

HttpResponse HttpServer::route(const HttpRequest &req) {
    const std::string &p = req.path;
    // The Application UI is a native C++ window; this server only hosts a thin
    // remote-display transport for headless hosts (no rendering happens here).
    if (p == "/" || p == "/ui/" || p == "/ui" || p == "/remote.html")
        return HttpResponse::file((fs::path(eng_->root) / "ui" / "remote.html").string());
    if (p.rfind("/api/", 0) == 0) return route_api(req);
    if (p.rfind("/exports/", 0) == 0) {
        std::string rel = p.substr(9);
        if (rel.find("..") != std::string::npos) return HttpResponse::error(400, "bad path");
        return HttpResponse::file((fs::path(eng_->root) / "exports" / rel).string());
    }
    return HttpResponse::error(404, "unknown route: " + p);
}

HttpResponse HttpServer::route_api(const HttpRequest &req) {
    const std::string &p = req.path;
    auto *e = eng_;
    if (req.method == "GET") {
        if (p == "/api/ui/snapshot") {
            int q = std::stoi(req.param("q", "75"));
            uint8_t *data = nullptr; int len = 0;
            if (ve_ui_snapshot_jpeg(e, q, &data, &len) != VE_OK)
                return HttpResponse::error(503, "native UI not running");
            std::vector<uint8_t> b(data, data + len);
            ve_free(data);
            return HttpResponse::bytes(b, "image/jpeg");
        }
        if (p == "/api/ui/info") {
            Json j = Json::object();
            j["headless"] = ve_ui_headless(e) != 0;
            j["backend"] = std::string(ve_ui_backend(e));
            j["width"] = ve_ui_width(e);
            j["height"] = ve_ui_height(e);
            j["mode"] = e->ui_mode;
            return HttpResponse::json(j);
        }
        if (p == "/api/state") {
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            return HttpResponse::json(e->state_json());
        }
        if (p == "/api/media") {
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            return HttpResponse::json(e->media_json());
        }
        if (p == "/api/effects") {
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            return HttpResponse::json(e->catalog_json());
        }
        if (p == "/api/ui") {
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            return HttpResponse::json(e->lua ? e->lua->export_ui_config() : Json::object());
        }
        if (p == "/api/thumbnail") {
            std::string id = req.param("id");
            int w = std::stoi(req.param("w", "320")), h = std::stoi(req.param("h", "180"));
            if (req.param("t").empty()) {
                uint8_t *data = nullptr; int len = 0;
                if (ve_media_thumbnail(e, id.c_str(), w, h, &data, &len) != VE_OK)
                    return HttpResponse::error(404, "thumbnail failed");
                std::vector<uint8_t> b(data, data + len);
                ve_free(data);
                return HttpResponse::bytes(b, "image/jpeg");
            }
            // Explicit time requested: decode that frame directly.
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            auto src = e->resolver(id);
            if (!src) return HttpResponse::error(404, "media not found");
            double t = std::stod(req.param("t"));
            auto f = src->video_at(t, w, h);
            if (!f.valid()) return HttpResponse::error(404, "frame decode failed");
            auto jpg = encode_jpeg(f.pixels(), w, h, 78);
            return HttpResponse::bytes(jpg, "image/jpeg");
        }
        if (p == "/api/frame") {
            double t = std::stod(req.param("time", "0"));
            int w = std::stoi(req.param("w", "960")), h = std::stoi(req.param("h", "540"));
            int q = std::stoi(req.param("q", "82"));
            uint8_t *data = nullptr; int len = 0;
            ve_project *proj = ve_project_create(e);
            int rc = ve_render_jpeg(e, proj, t, w, h, &data, &len, q);
            ve_project_destroy(proj);
            if (rc != VE_OK) return HttpResponse::error(500, "render failed");
            std::vector<uint8_t> b(data, data + len);
            ve_free(data);
            return HttpResponse::bytes(b, "image/jpeg");
        }
        if (p == "/api/waveform") {
            std::string id = req.param("id");
            int buckets = std::stoi(req.param("buckets", "256"));
            std::vector<float> peaks(buckets, 0.0f);
            ve_project *proj = ve_project_create(e);
            ve_render_waveform(e, proj, id.c_str(), buckets, peaks.data());
            ve_project_destroy(proj);
            Json arr = Json::array();
            for (float v : peaks) arr.push(Json((double)v));
            return HttpResponse::json(arr);
        }
        if (p == "/api/export/progress") {
            double prog = 0; char st[128] = {0};
            ve_export_progress(e, &prog, st, sizeof(st));
            Json j = Json::object();
            j["progress"] = prog; j["status"] = std::string(st);
            j["active"] = e->export_job.active.load();
            j["path"] = e->export_job.path;
            j["error"] = e->export_job.error;
            return HttpResponse::json(j);
        }
        if (p == "/api/lua/output") {
            Json j = Json::object();
            j["output"] = e->lua_output;
            return HttpResponse::json(j);
        }
        return HttpResponse::error(404, "unknown API route");
    }
    if (req.method == "POST") {
        if (p == "/api/ui/event") {
            if (ve_ui_event_json(e, req.body.c_str()) != VE_OK)
                return HttpResponse::error(400, "bad event");
            return HttpResponse::json(Json(true));
        }
        if (p == "/api/action") return post_action(req);
        if (p == "/api/console") return post_console(req);
        if (p == "/api/import") return post_import(req);
        if (p == "/api/lua/call") {
            Json body;
            if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
            std::string fn = body["function"].as_str();
            std::string args = body["args"].dump();
            char out[65536] = {0};
            char err[4096] = {0};
            int rc = ve_lua_call(e, fn.c_str(), args.c_str(), out, sizeof(out));
            Json j = Json::object();
            j["ok"] = rc == VE_OK;
            if (rc == VE_OK) {
                Json parsed;
                if (Json::parse(out, parsed)) j["result"] = parsed;
                else j["result"] = std::string(out);
            } else j["error"] = std::string(err);
            return HttpResponse::json(j);
        }
        if (p == "/api/lua/reload") {
            char err[4096] = {0};
            int rc = ve_lua_reload(e, err, sizeof(err));
            Json j = Json::object();
            j["ok"] = rc == VE_OK;
            j["error"] = std::string(err);
            return HttpResponse::json(j);
        }
        if (p == "/api/export") {
            Json body;
            if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
            std::string path = body["path"].as_str("exports/export.mp4");
            if (path.find('/') == std::string::npos)
                path = (fs::path(e->root) / "exports" / path).string();
            fs::create_directories(fs::path(path).parent_path());
            int w = body["width"].as_int(0), h = body["height"].as_int(0);
            ve_project *proj = ve_project_create(e);
            int rc = ve_export_start(e, proj, path.c_str(), w, h);
            ve_project_destroy(proj);
            Json j = Json::object();
            j["ok"] = rc == VE_OK;
            j["path"] = path;
            if (rc != VE_OK) j["error"] = "export busy or invalid";
            return HttpResponse::json(j);
        }
        if (p == "/api/export/cancel") {
            ve_export_cancel(e);
            return HttpResponse::json(Json(true));
        }
        if (p == "/api/playhead") {
            Json body;
            if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            e->playhead = std::max(0.0, body["time"].as_num(e->playhead));
            e->playing = body["playing"].as_bool(e->playing);
            return HttpResponse::json(Json(true));
        }
    }
    return HttpResponse::error(405, "method not allowed");
}

HttpResponse HttpServer::post_action(const HttpRequest &req) {
    Json body;
    if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
    std::string action = body["action"].as_str();
    auto *e = eng_;
    ve_project *proj = ve_project_create(e);
    int rc = VE_ERR_INVALID;
    std::string err;
    auto id = body["id"].as_num(0);

    if (action == "add_clip") {
        ve_id cid = ve_project_add_clip(proj, body["media_id"].as_str().c_str(),
            body["track"].as_int(1), body["start"].as_num(0),
            body["offset"].as_num(0), body["duration"].as_num(5));
        rc = cid ? VE_OK : VE_ERR_INVALID;
        Json j = Json::object(); j["ok"] = rc == VE_OK; j["id"] = (double)cid;
        ve_project_destroy(proj);
        return HttpResponse::json(j);
    } else if (action == "remove_clip") {
        rc = ve_project_remove_clip(proj, (ve_id)id);
    } else if (action == "move_clip") {
        rc = ve_project_move_clip(proj, (ve_id)id, body["track"].as_int(0), body["start"].as_num(0));
    } else if (action == "trim_clip") {
        rc = ve_project_trim_clip(proj, (ve_id)id, body["start"].as_num(0),
            body["duration"].as_num(1), body["offset"].as_num(0));
    } else if (action == "split_clip") {
        rc = ve_project_split_clip(proj, (ve_id)id, body["at"].as_num(0));
    } else if (action == "duplicate_clip") {
        rc = ve_project_duplicate_clip(proj, (ve_id)id);
    } else if (action == "set_num") {
        rc = ve_project_set_num(proj, (ve_id)id, body["key"].as_str().c_str(), body["value"].as_num(0));
    } else if (action == "set_str") {
        rc = ve_project_set_str(proj, (ve_id)id, body["key"].as_str().c_str(), body["value"].as_str().c_str());
    } else if (action == "add_keyframe") {
        rc = ve_project_add_keyframe(proj, (ve_id)id, body["key"].as_str().c_str(),
            body["time"].as_num(0), body["value"].as_num(0));
    } else if (action == "clear_keyframes") {
        rc = ve_project_clear_keyframes(proj, (ve_id)id, body["key"].as_str().c_str());
    } else if (action == "add_effect") {
        rc = ve_project_add_effect(proj, (ve_id)id, body["effect"].as_str().c_str());
    } else if (action == "remove_effect") {
        rc = ve_project_remove_effect(proj, (ve_id)id, body["index"].as_int(0));
    } else if (action == "set_effect_param") {
        rc = ve_project_set_effect_param(proj, (ve_id)id, body["index"].as_int(0),
            body["param"].as_str().c_str(), body["value"].as_num(0));
    } else if (action == "enable_effect") {
        rc = ve_project_enable_effect(proj, (ve_id)id, body["index"].as_int(0),
            body["enabled"].as_bool(true) ? 1 : 0);
    } else if (action == "add_track") {
        rc = ve_project_add_track(proj, (ve_track_kind)body["kind"].as_int(0),
            body["name"].as_str("Track").c_str());
    } else if (action == "toggle_track") {
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        int idx = body["index"].as_int(-1);
        if (idx >= 0 && idx < (int)e->project->tracks.size()) {
            auto &t = e->project->tracks[idx];
            if (t.kind == VE_TRACK_AUDIO) t.muted = !t.muted; else t.hidden = !t.hidden;
            rc = VE_OK;
        }
    } else if (action == "remove_track") {
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        int idx = body["index"].as_int(-1);
        if (idx >= 0 && idx < (int)e->project->tracks.size() && e->project->tracks.size() > 1) {
            e->project->push_undo();
            e->project->tracks.erase(e->project->tracks.begin() + idx);
            // drop clips on the removed track and reindex the ones above it
            std::vector<Clip> keep;
            for (auto &c : e->project->clips) {
                if (c.track == idx) continue;
                if (c.track > idx) c.track -= 1;
                keep.push_back(c);
            }
            e->project->clips = keep;
            rc = VE_OK;
        }
    } else if (action == "set_profile") {
        rc = ve_project_set_profile(proj, body["width"].as_int(1280), body["height"].as_int(720),
            body["fps"].as_num(24), body["sample_rate"].as_int(44100));
    } else if (action == "undo") {
        rc = ve_project_undo(proj);
    } else if (action == "redo") {
        rc = ve_project_redo(proj);
    } else if (action == "save_project") {
        std::string path = body["path"].as_str("project.lumen.json");
        if (path.find('/') == std::string::npos)
            path = (fs::path(e->root) / "projects" / path).string();
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream f(path);
        if (!f) { ve_project_destroy(proj); return HttpResponse::error(500, "cannot write project"); }
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        f << e->state_json().dump(2);
        rc = VE_OK;
    } else if (action == "load_project") {
        std::string path = body["path"].as_str();
        if (path.find('/') == std::string::npos)
            path = (fs::path(e->root) / "projects" / path).string();
        std::ifstream f(path);
        if (!f) { ve_project_destroy(proj); return HttpResponse::error(404, "project not found"); }
        std::stringstream ss; ss << f.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j)) { ve_project_destroy(proj); return HttpResponse::error(400, "bad project JSON"); }
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        rc = e->project->load_json(j) ? VE_OK : VE_ERR_INVALID;
    } else if (action == "generate") {
        rc = ve_media_generate(e, body["kind"].as_str("neon").c_str(),
            body["name"].as_str("Generated").c_str(), body["duration"].as_num(6));
    } else if (action == "scan") {
        rc = ve_media_scan(e);
    } else {
        ve_project_destroy(proj);
        return HttpResponse::error(400, "unknown action: " + action);
    }
    ve_project_destroy(proj);
    Json j = Json::object();
    j["ok"] = rc == VE_OK;
    if (rc != VE_OK) j["error"] = err.empty() ? "action failed" : err;
    return HttpResponse::json(j);
}

HttpResponse HttpServer::post_console(const HttpRequest &req) {
    Json body;
    if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
    std::string code = body["code"].as_str();
    char err[8192] = {0};
    int rc = ve_lua_exec(eng_, code.c_str(), err, sizeof(err));
    Json j = Json::object();
    j["ok"] = rc == VE_OK;
    j["output"] = eng_->lua_output;
    j["error"] = std::string(err);
    return HttpResponse::json(j);
}

HttpResponse HttpServer::post_import(const HttpRequest &req) {
    Json body;
    if (!Json::parse(req.body, body)) return HttpResponse::error(400, "bad JSON");
    std::string path = body["path"].as_str();
    if (path.empty()) return HttpResponse::error(400, "path required");
    char id[128] = {0};
    int rc = ve_media_import(eng_, path.c_str(), id, sizeof(id));
    Json j = Json::object();
    j["ok"] = rc == VE_OK;
    j["id"] = std::string(id);
    if (rc != VE_OK) j["error"] = "cannot probe media file";
    return HttpResponse::json(j);
}

} // namespace ve
