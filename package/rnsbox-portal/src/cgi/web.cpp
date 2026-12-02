// web.cpp — see web.h.
#include "web.h"
#include "session.h"
#include "util.h"
#include <cstdlib>
#ifdef _WIN32
#include "supervisor.h"
#endif

namespace web {

std::string base() {
    const char* s = getenv("SCRIPT_NAME");
    return s && *s ? std::string(s) : std::string("/cgi-bin/portal");
}

bool require_auth(const http::Request& req, http::Response& res, bool json) {
    session::Info s = session::check(req.cookie(session::COOKIE_NAME));
    if (s.valid) return true;
    if (json) {
        res.status = "401 Unauthorized";
        res.content_type = "application/json";
        res.body = "{\"error\":\"auth required\"}";
    } else {
        std::string loc = base() + "/login";
        // Come back here after signing in. GET only: replaying a POST target as
        // a GET after login would just hit the dispatcher's 405. The dashboard
        // (base itself) is the default anyway, so it needs no next.
        if (req.method == "GET" && req.path != "/") {
            std::string here = base() + req.path;
            if (!req.query.empty()) here += "?" + req.query;
            if (is_local_next(here)) loc += "?next=" + http::url_encode(here);
        }
        res.redirect(loc);
    }
    return false;
}

bool is_local_next(const std::string& next) {
    std::string b = base();
    if (next != b && next.compare(0, b.size() + 1, b + "/") != 0) return false;
    if (next.find("//") != std::string::npos) return false;   // "//host" = protocol-relative
    for (unsigned char c : next)
        if (c == '\\' || c < 0x20 || c == 0x7f) return false;  // browsers read '\' as '/'
    return true;
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    size_t p = 0;
    while ((p = s.find(from, p)) != std::string::npos) { s.replace(p, from.size(), to); p += to.size(); }
    return s;
}

// The init script's own last "<name>: ..." line is the real failure reason
// (refused start, stale pidfile, lock still held, ...); scripts print nothing
// on success, so an empty result is normal there.
static std::string init_reason(const std::string& name, const util::RunResult& r) {
    if (r.timed_out) return "did not answer in time (see /var/log/messages)";
    std::string tag = name + ":";
    std::string found, line;
    size_t p = 0;
    while ((p = r.out.find(tag, p)) != std::string::npos) {
        size_t e = r.out.find('\n', p);
        if (e == std::string::npos) e = r.out.size();
        line = util::trim(r.out.substr(p + tag.size(), e - p - tag.size()));
        if (!line.empty()) found = line;
        p = e;
    }
    if (found.size() > 160) found.resize(160);
    return found;
}

bool run_init(const char* name, const char* arg, std::string* reason) {
    if (reason) reason->clear();
#ifdef _WIN32
    // No sysvinit here: the supervisor owns rnsd and no-ops the rest.
    return supervisor::run_init(name, arg);
#else
    std::string path = std::string("/etc/init.d/") + name;
    util::RunResult r = util::run({path, arg}, "", 25);
    if (reason) *reason = init_reason(name, r);
    return r.exit_code == 0;
#endif
}

void json_ok(http::Response& res) {
    res.content_type = "application/json";
    res.body = "{\"ok\":true}";
}

void json_err(http::Response& res, const std::string& msg, const char* status) {
    res.status = status;
    res.content_type = "application/json";
    res.body = std::string("{\"ok\":false,\"error\":\"") + http::json_escape(msg) + "\"}";
}

}  // namespace web
