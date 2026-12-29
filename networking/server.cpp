#include "networking/server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstring>

#include "httplib.h"

#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "platform/platform.hpp"
#include "storage/sandbox.hpp"
#include "webui/assets.hpp"

namespace pt {
using httplib::Request;
using httplib::Response;

namespace {
constexpr size_t kMaxBody = 11 << 20;   // a .torrent file
constexpr size_t kMaxJson = 1 << 20;
const char kCookie[] = "pt_session";

void send_json(Response& res, const json& j, int status = 200) {
  res.status = status;
  res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json; charset=utf-8");
}
void send_error(Response& res, const Error& e) {
  if (e.details.contains("retryAfter")) res.set_header("Retry-After", std::to_string(e.details["retryAfter"].get<int64_t>()));
  send_json(res, {{"error", e.code}, {"message", e.what()}, {"details", e.details}}, e.http);
}

json body(const Request& req) {
  if (req.body.empty()) return json::object();
  if (req.body.size() > kMaxJson) throw Error(413, "file_too_large", "request is too large");
  // the nesting check keeps a hostile body from exhausting the thread's stack
  int depth = 0;
  json j = json::parse(req.body, [&](int d, json::parse_event_t, json&) { depth = std::max(depth, d); if (d > 16) throw Error(400, "bad_request", "too deeply nested"); return true; }, false);
  if (j.is_discarded() || !j.is_object()) throw Error(400, "bad_request", "malformed JSON");
  return j;
}
std::string str(const json& j, const char* key, const char* def = nullptr) {
  auto it = j.find(key);
  if (it == j.end() && def) return def;
  if (it == j.end() || !it->is_string()) throw Error(400, "bad_request", std::string("missing field ") + key);
  return it->get<std::string>();
}
bool boolean(const json& j, const char* key, bool def) {
  auto it = j.find(key);
  if (it == j.end()) return def;
  if (!it->is_boolean()) throw Error(400, "bad_request", std::string("bad field ") + key);
  return it->get<bool>();
}
int integer(const json& j, const char* key) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) throw Error(400, "bad_request", std::string("missing field ") + key);
  auto v = it->get<int64_t>();
  if (v < INT32_MIN || v > INT32_MAX) throw Error(400, "bad_request", std::string("bad field ") + key);
  return int(v);
}
std::vector<int> priorities(const json& j) {
  auto it = j.find("priorities");
  if (it == j.end()) return {};
  if (!it->is_array() || it->size() > 20000) throw Error(400, "bad_selection", "bad file selection");
  std::vector<int> out;
  for (auto& v : *it) { if (!v.is_number_integer()) throw Error(400, "bad_selection", "bad file selection"); out.push_back(int(std::max<int64_t>(-1, std::min<int64_t>(8, v.get<int64_t>())))); }
  return out;
}
}  // namespace

struct WebServer::Impl {
  explicit Impl(Services sv) : s(std::move(sv)) {}
  Services s;
  httplib::Server http;
  std::thread thread;
  int64_t started = now_mono_ms();

  bool authenticate(const Request& req, Auth::Session& out) { return s.auth.check(cookie_value(req.get_header_value("Cookie"), kCookie), out); }

  // Runs before the body is read. Returns true when the request may proceed.
  bool guard(const Request& req, Response& res) {
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("X-Frame-Options", "DENY");
    res.set_header("Referrer-Policy", "no-referrer");
    res.set_header("Cross-Origin-Resource-Policy", "same-origin");
    res.set_header("Cross-Origin-Opener-Policy", "same-origin");
    res.set_header("Cache-Control", "no-store");
    res.set_header("Content-Security-Policy", "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; form-action 'none'; base-uri 'none'; frame-ancestors 'none'");
    Settings cfg = s.config.get();
    auto deny = [&](int http_status, const char* code, const char* msg) {
      res.set_header("Connection", "close");
      send_error(res, Error(http_status, code, msg));
      return false;
    };
    if (!is_private_address(req.remote_addr)) return deny(403, "not_local", "only the local network may connect");
    if (!cfg.lan_access && !is_loopback(req.remote_addr)) return deny(403, "lan_disabled", "network access is turned off");
    if (req.get_header_value_count("Host") != 1 || !host_allowed(req.get_header_value("Host"), cfg.web_port, cfg.allowed_hosts)) return deny(421, "bad_host", "unknown host name");
    bool read = req.method == "GET" || req.method == "HEAD";
    if (!read && req.method != "POST") return deny(405, "method_not_allowed", "method not allowed");
    std::string origin = req.get_header_value("Origin");
    if ((!read && origin.empty()) || (!origin.empty() && !origin_matches(origin, req.get_header_value("Host")))) return deny(403, "bad_origin", "cross-site request refused");
    if (!req.get_header_value("Sec-Fetch-Site").empty() && !read && req.get_header_value("Sec-Fetch-Site") != "same-origin") return deny(403, "bad_origin", "cross-site request refused");
    if (req.path.compare(0, 5, "/api/") != 0) return true;  // static files hold no data
    static const char* open_paths[] = {"/api/ping", "/api/session", "/api/auth/local", "/api/auth/pair"};
    for (auto p : open_paths) if (req.path == p) return true;
    Auth::Session ses;
    if (!authenticate(req, ses)) return deny(401, "login_required", "pair this device first");
    if (!read && !const_time_equal(req.get_header_value("X-PT-CSRF"), ses.csrf)) return deny(403, "bad_csrf", "the page is out of date, reload it");
    return true;
  }

  using Fn = std::function<json(const Request&, Response&)>;
  static httplib::Server::Handler wrap(Fn fn) {
    return [fn](const Request& req, Response& res) {
      try {
        json out = fn(req, res);
        if (!out.is_discarded()) send_json(res, out);
      } catch (const Error& e) {
        send_error(res, e);
      } catch (const json::exception& e) {
        log::warn("web", req.path + ": " + e.what());
        send_error(res, Error(400, "bad_request", "malformed request"));
      } catch (const std::exception& e) {
        log::error("web", std::string("internal error: ") + e.what());
        send_error(res, Error(500, "internal", "internal error"));
      }
    };
  }
  void get(const char* p, Fn f) { http.Get(p, wrap(std::move(f))); }
  void post(const char* p, Fn f) { http.Post(p, wrap(std::move(f))); }

  static void set_cookie(Response& res, const std::string& token) {
    res.set_header("Set-Cookie", std::string(kCookie) + "=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" + (token.empty() ? "0" : "7776000"));
  }

  // Resolves a user path and refuses to touch files of a torrent that is running.
  std::string changeable(const std::string& storage, const std::string& path) {
    std::string full = Sandbox::resolve(storage, path);
    if (s.engine.path_info(full).managed) throw Error(409, "in_use", "this belongs to a torrent; remove the torrent instead");
    return full;
  }

  json diagnostics() {
    Settings c = s.config.get();
    json t = s.engine.totals();
    return {{"app", {{"name", PT_NAME}, {"version", PT_VERSION}, {"platform", platform::name()}, {"uptime", (now_mono_ms() - started) / 1000}}},
            {"firmware", platform::firmware_version()}, {"engine", t},
            {"web", {{"port", c.web_port}, {"addresses", platform::lan_addresses()}, {"lanAccess", c.lan_access}}},
            {"memory", {{"used", platform::memory_used()}, {"peak", platform::memory_peak()}, {"limitMb", c.memory_limit_mb}}},
            {"storages", Sandbox::storages(c.reserve_mb)},
            {"previousExit", s.run.previous_exit()}, {"previousUnclean", s.run.previous_unclean()}, {"safeMode", s.run.safe_mode()},
            {"services", {{"websrv", port_open_locally(8080)}, {"payloadManager", port_open_locally(8084)}}},
            {"tile", s.tile.status()}};
  }

  void routes() {
    http.set_payload_max_length(kMaxBody);
    http.set_read_timeout(15);
    http.set_write_timeout(15);
    http.set_keep_alive_timeout(10);
    http.set_keep_alive_max_count(200);
    http.new_task_queue = [] { return new httplib::ThreadPool(16, 16, 64); };
    http.set_pre_routing_handler([this](const Request& req, Response& res) {
      try {
        return guard(req, res) ? httplib::Server::HandlerResponse::Unhandled : httplib::Server::HandlerResponse::Handled;
      } catch (const std::exception& e) {
        log::error("web", e.what());
        send_error(res, Error(500, "internal", "internal error"));
        return httplib::Server::HandlerResponse::Handled;
      }
    });
    http.set_exception_handler([](const Request&, Response& res, std::exception_ptr) { send_error(res, Error(500, "internal", "internal error")); });
    http.set_error_handler([](const Request&, Response& res) {
      if (res.body.empty()) send_error(res, Error(res.status, res.status == 404 ? "not_found" : res.status == 413 ? "file_too_large" : "bad_request", "request failed"));
    });

    for (size_t i = 0; i < pt_assets_count; i++) {
      const PtAsset* a = &pt_assets[i];
      http.Get(a->path, [a](const Request&, Response& res) {
        res.set_content(reinterpret_cast<const char*>(a->data), a->size, a->type);
      });
    }

    // ---- session
    get("/api/ping", [](auto&, auto&) { return json{{"app", PT_NAME}, {"version", PT_VERSION}}; });
    get("/api/session", [this](const Request& req, Response&) {
      Auth::Session ses;
      bool ok = authenticate(req, ses), local = is_loopback(req.remote_addr);
      json j = {{"authenticated", ok}, {"localScreen", local}, {"language", s.config.get().language}, {"version", PT_VERSION}, {"platform", platform::name()}};
      if (ok) j["csrf"] = ses.csrf;
      return j;
    });
    post("/api/auth/local", [this](const Request& req, Response& res) {
      if (!is_loopback(req.remote_addr)) throw Error(403, "not_local_screen", "only the console itself can do this");
      set_cookie(res, s.auth.local_session());
      return json{{"ok", true}};
    });
    post("/api/auth/pair", [this](const Request& req, Response& res) {
      json b = body(req);
      set_cookie(res, s.auth.pair(req.remote_addr, str(b, "code"), str(b, "device", "Device")));
      return json{{"ok", true}};
    });
    post("/api/auth/logout", [this](const Request& req, Response& res) {
      Auth::Session ses;
      if (authenticate(req, ses)) s.auth.revoke(ses.key);
      set_cookie(res, "");
      return json{{"ok", true}};
    });
    get("/api/auth/devices", [this](const Request& req, Response&) {
      Auth::Session ses;
      authenticate(req, ses);
      json urls = json::array();
      for (auto& a : platform::lan_addresses()) urls.push_back("http://" + a + ":" + std::to_string(s.config.get().web_port) + "/");
      return json{{"devices", s.auth.devices(ses.key)}, {"code", s.auth.code()}, {"urls", urls}};
    });
    post("/api/auth/revoke", [this](const Request& req, Response&) { s.auth.revoke(str(body(req), "key")); return json{{"ok", true}}; });
    post("/api/auth/code", [this](auto&, auto&) { return json{{"code", s.auth.renew_code()}}; });

    // ---- torrents
    get("/api/overview", [this](auto&, auto&) {
      Settings c = s.config.get();
      return json{{"totals", s.engine.totals()}, {"torrents", s.engine.torrents()}, {"storages", Sandbox::storages(c.reserve_mb)},
                  {"downloadStorage", c.download_storage}, {"safeMode", s.run.safe_mode()}, {"installer", s.installer.status()["job"]}};
    });
    post("/api/torrents/magnet", [this](const Request& req, Response&) { return json{{"id", s.engine.add_magnet(str(body(req), "uri"))}}; });
    post("/api/torrents/file", [this](const Request& req, Response&) {
      if (req.get_header_value("Content-Type").compare(0, 24, "application/octet-stream") != 0) throw Error(415, "bad_request", "send the .torrent file as application/octet-stream");
      return json{{"id", s.engine.add_file(req.body)}};
    });
    post("/api/torrents/from-storage", [this](const Request& req, Response&) {
      json b = body(req);
      return json{{"id", s.engine.add_file(read_file(Sandbox::resolve(str(b, "storage"), str(b, "path")), 10 << 20))}};
    });
    get("/api/torrents/:id", [this](const Request& req, Response&) { return s.engine.details(req.path_params.at("id")); });
    post("/api/torrents/:id/:action", [this](const Request& req, Response&) {
      std::string id = req.path_params.at("id"), a = req.path_params.at("action");
      json b = body(req);
      if (a == "start") s.engine.begin(id, priorities(b));
      else if (a == "files") s.engine.set_files(id, priorities(b));
      else if (a == "pause") s.engine.pause(id);
      else if (a == "resume") s.engine.resume(id);
      else if (a == "recheck") s.engine.recheck(id);
      else if (a == "queue") s.engine.move_in_queue(id, str(b, "move"));
      else if (a == "limits") s.engine.set_limits(id, integer(b, "downloadKib"), integer(b, "uploadKib"));
      else if (a == "remove") s.engine.remove(id, boolean(b, "deleteFiles", false));
      else throw Error(404, "not_found", "unknown action");
      return json{{"ok", true}};
    });
    post("/api/engine/paused", [this](const Request& req, Response&) { s.engine.set_session_paused(boolean(body(req), "paused", true)); return json{{"ok", true}}; });

    // ---- files
    get("/api/files", [](const Request& req, Response&) { return Sandbox::list(req.get_param_value("storage"), req.get_param_value("path")); });
    post("/api/files/mkdir", [](const Request& req, Response&) { json b = body(req); Sandbox::mkdir(str(b, "storage"), str(b, "path")); return json{{"ok", true}}; });
    post("/api/files/rename", [this](const Request& req, Response&) {
      json b = body(req);
      changeable(str(b, "storage"), str(b, "path"));
      Sandbox::rename(str(b, "storage"), str(b, "path"), str(b, "name"));
      return json{{"ok", true}};
    });
    post("/api/files/delete", [this](const Request& req, Response&) {
      json b = body(req);
      changeable(str(b, "storage"), str(b, "path"));
      Sandbox::remove(str(b, "storage"), str(b, "path"));
      return json{{"ok", true}};
    });

    // ---- homebrew
    get("/api/installer", [this](auto&, auto&) { json j = s.installer.status(); j["installed"] = s.installer.installed(); return j; });
    get("/api/installer/icon", [this](const Request&, Response& res) {
      std::string png = s.installer.icon();
      if (png.empty()) throw Error(404, "not_found", "no icon");
      res.set_content(png, "image/png");
      return json(json::value_t::discarded);
    });
    post("/api/installer/inspect", [this](const Request& req, Response&) {
      json b = body(req);
      std::string full = Sandbox::resolve(str(b, "storage"), str(b, "path"));
      auto info = s.engine.path_info(full);
      if (info.managed && !info.complete) throw Error(409, "incomplete", "the download is not complete or has not been verified yet", {{"id", info.id}});
      s.installer.inspect(full, info.id, {{"storage", str(b, "storage")}, {"path", str(b, "path")}});
      return json{{"ok", true}};
    });
    post("/api/installer/install", [this](const Request& req, Response&) {
      json b = body(req);
      s.installer.install(str(b, "inspection"), str(b, "name"), boolean(b, "replace", false), boolean(b, "accept", false));
      return json{{"ok", true}};
    });
    post("/api/installer/cancel", [this](auto&, auto&) { s.installer.cancel(); return json{{"ok", true}}; });
    post("/api/installer/uninstall", [this](const Request& req, Response&) { return s.installer.uninstall(str(body(req), "name")); });

    // ---- settings, diagnostics, system
    get("/api/settings", [this](auto&, auto&) { return json{{"settings", to_json(s.config.get())}, {"storages", Sandbox::storages(s.config.get().reserve_mb)}, {"tile", s.tile.status()}}; });
    post("/api/settings", [this](const Request& req, Response&) {
      Settings before = s.config.get(), after = s.config.update(body(req));
      s.engine.apply(after);
      return json{{"settings", to_json(after)}, {"restartRequired", before.web_port != after.web_port || before.disk_backend != after.disk_backend}};
    });
    get("/api/diagnostics", [this](auto&, auto&) { json d = diagnostics(); d["log"] = log::recent(200); return d; });
    get("/api/diagnostics/export", [this](const Request&, Response& res) {
      std::string text = std::string(PT_NAME " " PT_VERSION " diagnostics\n") + log::redact(diagnostics().dump(2, ' ', false, json::error_handler_t::replace)) + "\n\n" + log::export_all();
      res.set_header("Content-Disposition", "attachment; filename=\"prosperotorrent-diagnostics.txt\"");
      res.set_content(text, "text/plain; charset=utf-8");
      return json(json::value_t::discarded);
    });
    post("/api/system/tile", [this](auto&, auto&) { s.tile.add(s.config.get().web_port); return json{{"ok", true}}; });
    post("/api/system/quit", [this](auto&, auto&) { s.quit("requested in the interface"); return json{{"ok", true}}; });
    get("/api/update", [this](auto&, auto&) { return s.update.status(); });
    post("/api/update/check", [this](auto&, auto&) { return s.update.check(); });
    post("/api/update/install", [this](auto&, auto&) {
      json r = s.update.install();
      s.quit("update");
      return r;
    });
  }
};

WebServer::WebServer(Services s) : p_(new Impl(std::move(s))) { p_->routes(); }
WebServer::~WebServer() { stop(); }

void WebServer::start() {
  Settings c = p_->s.config.get();
  port_ = c.web_port;
  p_->http.set_address_family(AF_INET);
  p_->http.set_socket_options([](socket_t fd) { int on = 1; ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)); });
  if (!p_->http.bind_to_port(c.lan_access ? "0.0.0.0" : "127.0.0.1", port_)) throw Error(500, "port_busy", "port " + std::to_string(port_) + " cannot be opened");
  p_->thread = std::thread([this] {
    platform::set_thread_name("pt-web");
    p_->http.listen_after_bind();
  });
  p_->http.wait_until_ready();
}

void WebServer::stop() {
  p_->http.stop();
  if (p_->thread.joinable()) p_->thread.join();
}
bool WebServer::running() const { return p_->http.is_running(); }

bool port_open_locally(int port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  timeval tv{0, 300000};
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(uint16_t(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  ::close(fd);
  return ok;
}

bool instance_running(int port) {
  if (!port_open_locally(port)) return false;
  httplib::Client c("127.0.0.1", port);
  c.set_connection_timeout(1);
  c.set_read_timeout(2);
  auto r = c.Get("/api/ping");
  return r && r->status == 200 && r->body.find(PT_NAME) != std::string::npos;
}

}  // namespace pt
