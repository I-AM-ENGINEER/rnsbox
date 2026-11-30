// routes_sysup.cpp — Settings: System update. The box takes the SD image
// itself (rnsbox-<board>.img or .img.xz), unpacks and checks it, and
// installs it on the next boot; rnsbox-sysup (board/common/sysup) does the
// work. The CGI only moves the bytes and reads its state files.
//
// uhttpd caps a CGI body at 256 KiB, so the browser posts the image in
// chunks (POST /settings/sysup/chunk?off=N, raw body) — the same scheme as
// the HaLow firmware upload.

#include "routes.h"
#include "util.h"
#include "web.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

using http::Request;
using http::Response;

namespace routes {

namespace {

constexpr const char* DIR = "/var/lib/rnsbox-sysup";
constexpr const char* TOOL = "/usr/sbin/rnsbox-sysup";
constexpr long long MAX_UPLOAD = 1024LL * 1024 * 1024;
constexpr size_t MAX_CHUNK = 256 * 1024;
constexpr long long MARGIN = 24LL * 1024 * 1024;   // room for the unpack

std::string path(const char* name) { return std::string(DIR) + "/" + name; }

bool available() { return ::access(TOOL, X_OK) == 0; }

// A state file is JSON written by rnsbox-sysup; it is passed through as is
// (bounded, and only when it does look like one object).
std::string json_file(const char* name) {
    std::string s = util::trim(util::read_file(path(name), 64 * 1024));
    if (s.size() < 2 || s.front() != '{' || s.back() != '}') return "null";
    return s;
}

bool present(const char* name) {
    return !util::trim(util::read_file(path(name), 4)).empty();
}

long long file_size(const std::string& p) {
    struct stat st;
    if (::stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    return (long long)st.st_size;
}

long long free_bytes() {
    struct statvfs vfs;
    if (::statvfs(::access(DIR, W_OK) == 0 ? DIR : "/", &vfs) != 0) return 0;
    return (long long)vfs.f_bavail * (long long)vfs.f_frsize;
}

std::string q(const std::string& s) { return "\"" + http::json_escape(s) + "\""; }

void send_json(Response& res, const std::string& body) {
    res.content_type = "application/json";
    res.body = body;
}

// The one string field of a small JSON object of our own making.
std::string field(const std::string& js, const char* key) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = js.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    std::string out;
    while (p < js.size() && js[p] != '"') {
        if (js[p] == '\\' && p + 1 < js.size() && js[p + 1] == '"') { out += '"'; p += 2; continue; }
        if (js[p] == '\\' && p + 1 < js.size() && js[p + 1] == 'n') { out += ' '; p += 2; continue; }
        out += js[p++];
    }
    return out;
}

std::string status_body() {
    std::string out = "{";
    out += "\"available\":" + std::string(available() ? "true" : "false");
    out += ",\"board\":" + q(util::trim(util::read_file("/etc/rnsbox/board.id", 128)));
    out += ",\"version\":" + q(util::trim(util::read_file("/etc/rnsbox/image.ver", 128)));
    out += ",\"free\":" + std::to_string(free_bytes());
    out += ",\"max\":" + std::to_string(MAX_UPLOAD);
    out += ",\"uploaded\":" + std::to_string(file_size(path("incoming.img")));
    out += ",\"staged\":" + json_file("staged.json");
    out += ",\"progress\":" + json_file("progress.json");
    out += ",\"pending\":" + std::string(present("pending.json") ? "true" : "false");
    out += ",\"result\":" + json_file("result.json");
    out += "}";
    return out;
}

// rnsbox-sysup answers a command with one JSON line.
std::string tool(const std::vector<std::string>& argv, int timeout_s) {
    util::RunResult r = util::run(argv, "", timeout_s, 16 * 1024);
    std::string out = util::trim(r.out);
    if (!out.empty() && out.front() == '{') return out;
    if (!out.empty()) return "{\"error\":" + q(out.substr(0, 300)) + "}";
    return r.timed_out ? "{\"error\":\"rnsbox-sysup timed out\"}"
                       : "{\"error\":\"rnsbox-sysup failed to run\"}";
}

// The tool prints its JSON with indentation ("ok": true); judge it without
// the whitespace. A match judged by the exact '"ok":true' never fired, and
// the install answered 409 with an "ok" body - and never rebooted.
bool tool_ok(const std::string& r) {
    std::string t;
    for (char c : r) if (c != ' ' && c != '\t' && c != '\n' && c != '\r') t += c;
    return t.find("\"ok\":true") != std::string::npos;
}

// The unpack takes minutes on a small SoC: it runs detached and reports
// through its state files.
bool spawn(const std::vector<std::string>& argv) {
#ifndef _WIN32
    pid_t pid = ::fork();
    if (pid == 0) {
        ::setsid();
        int nul = ::open("/dev/null", O_RDWR);
        if (nul >= 0) { ::dup2(nul, 0); ::dup2(nul, 1); ::dup2(nul, 2); if (nul > 2) ::close(nul); }
        std::vector<char*> av;
        for (const std::string& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        ::execv(av[0], av.data());
        _exit(127);
    }
    return pid > 0;
#else
    (void)argv;
    return false;
#endif
}

// Reboot once the response is out: this CGI answers first (no shell, no
// external command; init shuts the box down the usual way).
bool reboot_later() {
#ifndef _WIN32
    pid_t pid = ::fork();
    if (pid == 0) {
        ::setsid();
        // uhttpd may tear the CGI's group down after it exits: survive that
        for (int s : {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGPIPE}) ::signal(s, SIG_IGN);
        int nul = ::open("/dev/null", O_RDWR);
        if (nul >= 0) { ::dup2(nul, 0); ::dup2(nul, 1); ::dup2(nul, 2); if (nul > 2) ::close(nul); }
        ::sleep(3);
        ::sync();
        // the kernel call, not /sbin/reboot: nothing in between to fail quietly
        ::reboot(RB_AUTOBOOT);
        ::execl("/sbin/reboot", "reboot", (char*)nullptr);
        _exit(127);
    }
    return pid > 0;
#else
    return false;
#endif
}

bool valid_sha256(const std::string& s) {
    if (s.empty()) return true;
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

}  // namespace

bool sysup_available() { return available(); }

void sysup_status(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    send_json(res, status_body());
}

// POST size=<bytes>: room for the upload, and nothing left of an earlier one.
void sysup_begin(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    if (!available()) { res.status = "503 Service Unavailable"; send_json(res, "{\"error\":\"this image cannot unpack updates\"}"); return; }
    char* end = nullptr;
    long long size = strtoll(req.f("size").c_str(), &end, 10);
    if (!end || *end || size <= 0 || size > MAX_UPLOAD) {
        res.status = "400 Bad Request";
        send_json(res, "{\"error\":\"bad size\"}");
        return;
    }
    long long have = free_bytes() + file_size(path("incoming.img"));
    if (have < size + MARGIN) {
        res.status = "507 Insufficient Storage";
        send_json(res, "{\"error\":\"not enough space on the flash: " + std::to_string(have / 1048576) +
                       " MiB free, " + std::to_string((size + MARGIN) / 1048576) + " MiB needed\"}");
        return;
    }
    std::string r = tool({TOOL, "begin", "--size", std::to_string(size)}, 30);
    if (!tool_ok(r)) { res.status = "409 Conflict"; send_json(res, r); return; }
    send_json(res, r);
}

// POST raw body at ?off=N: in order, never past the end.
void sysup_chunk(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    char* end = nullptr;
    long long off = strtoll(req.a("off").c_str(), &end, 10);
    if (!end || *end || off < 0 || req.body.empty() || req.body.size() > MAX_CHUNK || off > MAX_UPLOAD) {
        res.status = "400 Bad Request";
        send_json(res, "{\"error\":\"bad chunk\"}");
        return;
    }
    int fd = ::open(path("incoming.img").c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) { res.status = "500 Internal Server Error"; send_json(res, "{\"error\":\"no upload started\"}"); return; }
    struct stat st;
    if (::fstat(fd, &st) != 0 || (long long)st.st_size != off) {
        ::close(fd);
        res.status = "409 Conflict";
        send_json(res, "{\"error\":\"chunks out of order: start the upload again\"}");
        return;
    }
    size_t written = 0;
    while (written < req.body.size()) {
        ssize_t w = ::pwrite(fd, req.body.data() + written, req.body.size() - written,
                             (off_t)off + (off_t)written);
        if (w <= 0) {
            ::close(fd);
            res.status = "500 Internal Server Error";
            send_json(res, std::string("{\"error\":\"") + (errno == ENOSPC ? "the flash is full" : "write failed") + "\"}");
            return;
        }
        written += (size_t)w;
    }
    ::close(fd);
    send_json(res, "{\"ok\":true,\"off\":" + std::to_string(off + (long long)written) + "}");
}

// POST sha256=<hex|empty>: unpack and check, detached.
void sysup_prepare(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    std::string sha = util::trim(req.f("sha256"));
    if (!valid_sha256(sha)) { res.status = "400 Bad Request"; send_json(res, "{\"error\":\"a SHA-256 is 64 hex characters\"}"); return; }
    if (!file_size(path("incoming.img"))) { res.status = "409 Conflict"; send_json(res, "{\"error\":\"nothing uploaded\"}"); return; }
    std::vector<std::string> argv = {TOOL, "prepare"};
    if (!sha.empty()) { argv.push_back("--sha256"); argv.push_back(sha); }
    if (!spawn(argv)) { res.status = "500 Internal Server Error"; send_json(res, "{\"error\":\"cannot start the unpack\"}"); return; }
    send_json(res, "{\"ok\":true}");
}

// POST: the checked image goes on at the next reboot; this one reboots.
void sysup_install(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    std::string r = tool({TOOL, "stage"}, 20);
    if (!tool_ok(r)) { res.status = "409 Conflict"; send_json(res, r); return; }
    if (!reboot_later()) { res.status = "500 Internal Server Error"; send_json(res, "{\"error\":\"scheduled, but the reboot could not be started: reboot by hand\"}"); return; }
    send_json(res, r);
}

void sysup_clear(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    std::string r = tool({TOOL, "clear"}, 30);
    if (!tool_ok(r)) { res.status = "409 Conflict"; }
    send_json(res, r);
}

}  // namespace routes
