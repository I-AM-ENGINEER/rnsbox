// simulate.cpp — the board simulator of the Windows build; see simulate.h.
#ifdef _WIN32

#include "simulate.h"

#include <shellapi.h>
#include <winioctl.h>

#include "compat.h"
#include "json.h"
#include "pinout.h"
#include "render.h"
#include "routes.h"
#include "session.h"
#include "util.h"
#include "web.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace simulate {
namespace {

// pinout.h: the board this process plays. Set for the boards --simulate
// starts: the start page they list each other from.
const char* const HOOK = "RNSBOX_BOARD";
const char* const HUB_URL = "RNSBOX_SIM_HUB";

const char* const SIM_CONFIG =
    "# Reticulum config - board simulator.\n"
    "# rnsd is never started here; the file only gives the Reticulum tab\n"
    "# something to show. On the box the image writes its own at first boot.\n"
    "[reticulum]\n"
    "  enable_transport = Yes\n"
    "  share_instance = Yes\n"
    "  shared_instance_port = 37428\n"
    "  instance_control_port = 37429\n"
    "  panic_on_interface_error = No\n"
    "\n"
    "[logging]\n"
    "  loglevel = 4\n"
    "\n"
    "[interfaces]\n"
    "  # None: the simulator has no radio.\n";

std::string join(const std::vector<std::string>& v, const char* sep) {
    std::string o;
    for (const auto& s : v) o += (o.empty() ? "" : sep) + s;
    return o;
}

std::string Q(const std::string& s) { return "\"" + http::json_escape(s) + "\""; }

// The board this process plays ("" when it plays none).
std::string played() {
    const char* e = getenv(HOOK);
    return (e && *e) ? std::string(e) : std::string();
}

std::string maps_dir() {
    return compat::exe_dir() + "\\root\\usr\\share\\rnsbox-portal\\pinout";
}

bool present(const std::string& win_path) {
    return GetFileAttributesA(win_path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// A map key that names <vendor>/<dir> paths under board/, mirrored into the
// bundle ("firmware": one; "overlays": the image's rootfs overlays in the
// config's order) - as path pieces; only plain relative paths come back.
std::vector<std::string> map_dirs(const std::string& id, const char* key) {
    std::vector<std::string> out;
    json::Value root;
    std::string err;
    const std::string text = util::read_file(pinout::dir() + "\\" + id + ".json", 256 * 1024);
    if (text.empty() || !json::parse(text, root, err)) return out;
    const json::Value* v = root.find(key);
    if (!v) return out;
    const std::vector<json::Value> one = v->is_array() ? v->arr : std::vector<json::Value>{*v};
    for (const json::Value& e : one) {
        if (!e.is_string()) continue;
        bool plain = e.str.find("..") == std::string::npos;
        for (unsigned char c : e.str)
            if (!(isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.')) plain = false;
        if (plain) out.push_back(e.str);
    }
    return out;
}

// The map's "firmware" - <vendor>/<dir> under board/, where the image's
// config.txt is - as a path piece; "" when the map has none.
std::string firmware_dir(const std::string& id) {
    const std::vector<std::string> v = map_dirs(id, "firmware");
    return v.empty() ? std::string() : v[0];
}

std::string exe_path() {
    char buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    return (n > 0 && n < sizeof buf) ? std::string(buf, n) : std::string();
}

// Delete a directory with everything in it. A reparse point (a junction, a
// symlink) goes itself, never what it points to.
void remove_tree(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string name = fd.cFileName;
            if (name == "." || name == "..") continue;
            std::string p = dir + "\\" + name;
            bool dir_link = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (dir_link && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) remove_tree(p);
            else if (dir_link) RemoveDirectoryA(p.c_str());
            else DeleteFileA(p.c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

// The plain files of `from` that `to` has not (one level, no subdirectories).
void seed_files(const std::string& from, const std::string& to) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((from + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string name = fd.cFileName;
        if (name == "." || name == "..") continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!present(to + "\\" + name))
            CopyFileA((from + "\\" + name).c_str(), (to + "\\" + name).c_str(), TRUE);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// <root>/dev/mem with the pad registers as a plain boot leaves them: the
// map's boot value where it knows one, 0 elsewhere. Marked sparse - the block
// sits at 0x03001000, and only its few dozen registers are anything.
void write_registers(const pinout::Board& b) {
    const std::string path = compat::map_path("/dev/mem");
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD ret = 0;
    DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ret, nullptr);
    for (const pinout::Pin& p : b.pins) {
        if (!p.has_mux || p.boot < 0) continue;
        uint32_t v = (uint32_t)p.boot & 0xffu;
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)((unsigned long long)b.mux_base + (unsigned long long)p.off);
        DWORD wrote = 0;
        if (SetFilePointerEx(h, at, nullptr, FILE_BEGIN))
            WriteFile(h, &v, sizeof v, &wrote, nullptr);
    }
    CloseHandle(h);
}

// ---- the start page ----

struct Kid {
    std::string id, log;
    int port = 0;
    HANDLE process = nullptr;   // kept: its exit is what the page reports
};

// Can a connection to the board's port be made? It listens once it is up.
bool listening(int port) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(0x7f000001);
    bool ok = connect(s, (sockaddr*)&a, sizeof a) == 0;
    closesocket(s);
    return ok;
}

// The last lines a board wrote, for a start page card when it has exited.
std::string log_tail(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return "";
    char buf[4096];
    size_t n = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz > (long)sizeof buf) fseek(f, sz - (long)sizeof buf, SEEK_SET);
        else rewind(f);
        n = fread(buf, 1, sizeof buf, f);
    }
    fclose(f);
    std::string tail(buf, n);
    std::vector<std::string> lines;
    size_t p = 0;
    while (p < tail.size()) {
        size_t e = tail.find('\n', p);
        std::string ln = util::trim(tail.substr(p, e == std::string::npos ? std::string::npos : e - p));
        p = (e == std::string::npos) ? tail.size() : e + 1;
        if (!ln.empty()) lines.push_back(ln);
    }
    if (lines.size() > 4) lines.erase(lines.begin(), lines.end() - 4);
    return join(lines, " / ");
}

std::string state_json(const std::vector<Kid>& kids) {
    std::string o = "[";
    for (size_t i = 0; i < kids.size(); ++i) {
        const Kid& k = kids[i];
        std::string st = "starting", detail;
        if (!k.process) {
            st = "exited";
            detail = "could not be started";
        } else if (WaitForSingleObject(k.process, 0) == WAIT_OBJECT_0) {
            DWORD code = 1;
            GetExitCodeProcess(k.process, &code);
            st = "exited";
            detail = "exit code " + std::to_string(code) + ": " + log_tail(k.log);
        } else if (listening(k.port)) {
            st = "up";
        }
        o += std::string(i ? "," : "") + "{\"id\":" + Q(k.id) + ",\"port\":" + std::to_string(k.port) +
             ",\"state\":" + Q(st) + ",\"detail\":" + Q(detail) + "}";
    }
    return o + "]";
}

std::string url_of(const Kid& k) {
    return "http://127.0.0.1:" + std::to_string(k.port) + "/cgi-bin/portal/";
}

std::string card(const Kid& k) {
    pinout::Board b;
    std::string name = k.id, meta = "no pin map", images;
    if (pinout::load(k.id, b)) {
        name = b.name;
        images = join(b.images, ", ");
        const int pins = (int)b.pins.size();
        if (b.headers.empty()) meta = "no GPIO header: everything goes over USB";
        else
            meta = (b.soc.empty() || b.soc == "-" ? "" : b.soc + " \u00b7 ") +
                   (b.logic.empty() || b.logic == "-" ? "" : b.logic + " logic \u00b7 ") +
                   (b.mux ? "pads switchable at run time" : "pads fixed by the firmware") +
                   " \u00b7 " + std::to_string(b.headers.size()) +
                   (b.headers.size() == 1 ? " header" : " headers") + ", " + std::to_string(pins) + " pins";
    }
    std::string o = "<div class=\"sb-card\"><div class=\"sb-top\"><strong>" + http::html_escape(name) +
                    "</strong><span class=\"badge warn\" data-board=\"" + http::html_escape(k.id) +
                    "\">starting\u2026</span></div>" +
                    "<div class=\"sb-meta\">" + http::html_escape(meta) + "</div>";
    if (!images.empty())
        o += "<div class=\"sb-meta\">Image" + std::string(b.images.size() == 1 ? "" : "s") + ": " +
             http::html_escape(images) + "</div>";
    o += "<div class=\"sb-meta sb-detail\" id=\"detail-" + http::html_escape(k.id) + "\"></div>" +
         "<a class=\"btn sb-open\" href=\"" + url_of(k) + "\">Open &rarr;</a></div>\n";
    return o;
}

std::string start_page(const std::vector<Kid>& kids) {
    std::string cards;
    for (const Kid& k : kids) cards += card(k);
    std::string o =
        "<!doctype html>\n<html lang=\"en\">\n<head>\n  <meta charset=\"utf-8\">\n"
        "  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        "  <title>RNSBox board simulator</title>\n"
        "  <link rel=\"stylesheet\" href=\"/style.css\">\n"
        "  <script>  // The portal's own theme choice: dark unless it was switched to light.\n"
        "  (function(){var t='dark';try{t=localStorage.getItem('rnsbox-theme')||'dark';}catch(e){}\n"
        "  if(t!=='light'&&t!=='dark')t='dark';document.documentElement.setAttribute('data-theme',t);})();</script>\n"
        "  <style>\n"
        "  .sb{max-width:1180px;margin:0 auto;padding:24px 20px 60px}\n"
        "  .sb-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:14px;margin:16px 0}\n"
        "  .sb-card{border:1px solid var(--border);border-radius:8px;background:var(--card);padding:12px 14px;"
        "display:flex;flex-direction:column;gap:6px}\n"
        "  .sb-top{display:flex;justify-content:space-between;align-items:center;gap:10px}\n"
        "  .sb-meta{font-size:12.5px;color:var(--muted)}\n"
        "  .sb-detail{font-family:var(--mono);font-size:11.5px;color:var(--err);word-break:break-word}\n"
        "  .sb-detail:empty{display:none}\n"
        "  .sb-open{margin-top:6px;align-self:flex-start}\n"
        "  </style>\n"
        "</head>\n<body>\n<main class=\"sb\">\n"
        "<h2>RNSBox board simulator</h2>\n"
        "<p class=\"muted\">The web pages of every board the images are built for, run on this PC - "
        "nothing to flash. Each board is its own box on its own port: open one and click through. "
        "Login <strong>admin / admin</strong>, once for all of them.</p>\n"
        "<div class=\"sb-grid\">\n" + cards + "</div>\n"
        "<section class=\"card\">\n  <h3>What is simulated, and what is not</h3>\n  <ul>\n"
        "  <li><strong>Pins</strong> - the whole tab, with working registers: Apply really switches the "
        "pads (in a file), and a change that waits for a reboot waits until <em>Reboot board</em> in the "
        "notice above the page. Settings &rarr; UART follows. Nothing reaches hardware.</li>\n"
        "  <li><strong>Not shown:</strong> WiFi, Console, Discovery and the HaLow flasher - this build has "
        "no radio, no terminal and no modem behind them. Reticulum is never started. RAM, CPU and the "
        "adapters on the dashboard are this PC's.</li>\n"
        "  <li><strong>Same pages for every image of a board:</strong> the rv64 and the arm64 image of a "
        "board differ under the hood only.</li>\n"
        "  <li><strong>State:</strong> a board keeps its saved pin assignment until <em>Reset to "
        "defaults</em> or <code>preview.cmd --reset</code>. Files: <code>build\\sim\\&lt;board&gt;</code>, "
        "logs in <code>build\\sim\\logs</code>. On the Raspberry Pi, <code>boot\\config.txt</code> there "
        "can be edited and the board rebooted, as on the box.</li>\n"
        "  <li><strong>Stop:</strong> close the console window or press Ctrl+C.</li>\n  </ul>\n</section>\n"
        "</main>\n"
        "<script>\n"
        "(function () {\n"
        "  function tick(wait) {\n"
        "    setTimeout(function () {\n"
        "      fetch('/state.json', {cache: 'no-store'}).then(function (r) { return r.json(); }).then(function (list) {\n"
        "        var pending = false;\n"
        "        list.forEach(function (b) {\n"
        "          var el = document.querySelector('[data-board=\"' + b.id + '\"]');\n"
        "          if (!el) return;\n"
        "          var cls = b.state === 'up' ? 'ok' : b.state === 'starting' ? 'warn' : 'err';\n"
        "          el.className = 'badge ' + cls;\n"
        "          el.textContent = b.state === 'up' ? 'up' : b.state === 'starting' ? 'starting\\u2026' : 'exited';\n"
        "          var d = document.getElementById('detail-' + b.id);\n"
        "          if (d) d.textContent = b.detail || '';\n"
        "          if (b.state !== 'up') pending = true;\n"
        "        });\n"
        "        tick(pending ? 1500 : 10000);\n"
        "      }).catch(function () { tick(3000); });\n"
        "    }, wait);\n"
        "  }\n"
        "  tick(300);\n"
        "})();\n"
        "</script>\n</body>\n</html>\n";
    return o;
}

// ---- one board process ----

std::string quote(const std::string& a) { return "\"" + a + "\""; }

// Start `cmd` with its output appended to `log`, inside `job`; the process
// handle, or null. (None of our arguments carries a quote, so the plain
// quoting above is exact.)
HANDLE spawn(const std::string& cmd, const std::string& log, HANDLE job) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE out = CreateFileA(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = out;
    si.hStdError = out;
    PROCESS_INFORMATION pi{};
    std::wstring w = compat::wide(cmd);
    std::vector<wchar_t> cl(w.begin(), w.end());
    cl.push_back(L'\0');
    // A line in the log per start, so the runs can be told apart.
    const char stamp[] = "\r\n--- start ---\r\n";
    DWORD wrote = 0;
    if (out != INVALID_HANDLE_VALUE) WriteFile(out, stamp, sizeof stamp - 1, &wrote, nullptr);
    BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) return nullptr;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

void send_all(SOCKET s, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = send(s, data.data() + off, (int)(data.size() - off), 0);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

// The start page answers: the page, its style sheet, the boards' state.
void hub_client(SOCKET s, std::shared_ptr<const std::vector<Kid>> kids) {
    std::string data;
    char buf[2048];
    while (data.find("\r\n") == std::string::npos && data.size() < 16 * 1024) {
        int n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) break;
        data.append(buf, (size_t)n);
    }
    std::istringstream head(data);
    std::string method, target;
    head >> method >> target;
    const std::string path = target.substr(0, target.find('?'));
    http::Response res;
    if (path == "/state.json") {
        res.content_type = "application/json";
        res.headers.push_back("Cache-Control: no-store");
        res.body = state_json(*kids);
    } else if (path == "/style.css") {
        res.content_type = "text/css; charset=utf-8";
        res.body = util::read_file(compat::exe_dir() + "\\root\\www\\style.css", 512 * 1024);
        if (res.body.empty()) res.status = "404 Not Found";
    } else if (path == "/health") {
        res.content_type = "application/json";
        res.body = "{\"ok\":true}";
    } else if (path == "/" || path == "/index.html") {
        res.headers.push_back("Cache-Control: no-store");
        res.body = start_page(*kids);
    } else {
        res.redirect("/");
    }
    std::string out = res.bytes(false);
    if (method == "HEAD") {
        size_t e = out.find("\r\n\r\n");
        if (e != std::string::npos) out.resize(e + 4);
    }
    send_all(s, out);
    closesocket(s);
}

std::atomic<bool> g_stop{false};

BOOL WINAPI hub_ctrl(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_stop = true;
        return TRUE;
    }
    return FALSE;
}

}  // namespace

std::string default_root(const std::string& board) {
    return compat::exe_dir() + "\\sim\\" + board;
}

bool prepare(const std::string& id, const std::string& root, std::string& why) {
    // The maps straight from the bundle: what a rebuilt exe ships, not a copy
    // an earlier start left under the root.
    _putenv_s("RNSBOX_PINOUT", maps_dir().c_str());
    const std::vector<std::string> known = pinout::list();
    pinout::Board b;
    if (std::find(known.begin(), known.end(), id) == known.end() || !pinout::load(id, b)) {
        why = "no pin map for it" +
              (known.empty() ? std::string(" - none is staged next to rnsbox.exe; rebuild")
                             : "; boards here: " + join(known, ", "));
        return false;
    }
    _putenv_s(HOOK, id.c_str());

    // ensure_tree() would seed this PC's Reticulum config, testnet peer and
    // all; the simulator never runs the daemon.
    compat::mkdirs(root + "\\etc\\reticulum");
    const std::string cfg = root + "\\etc\\reticulum\\config";
    if (!present(cfg)) util::write_file_atomic(cfg, SIM_CONFIG, 0644);
    // The portal configs the image carries, where the root has none yet:
    // the image's own overlays, the last of them first (it overrides the ones
    // before it, as at build time), then the common one; ensure_tree() then
    // fills in the rest.
    compat::mkdirs(root + "\\etc\\rnsbox");
    const std::vector<std::string> overlays = map_dirs(id, "overlays");
    for (size_t i = overlays.size(); i-- > 0; )
        seed_files(compat::exe_dir() + "\\root\\sim\\overlay\\" + overlays[i] + "\\etc\\rnsbox", root + "\\etc\\rnsbox");
    seed_files(compat::exe_dir() + "\\root\\sim\\overlay\\etc\\rnsbox", root + "\\etc\\rnsbox");
    // Pages and assets are the bundle's, afresh at every start.
    remove_tree(root + "\\usr");
    remove_tree(root + "\\www");
    return true;
}

bool boot(const std::string& id) {
    pinout::Board b;
    if (!pinout::load(id, b)) return false;
    compat::mkdirs(compat::map_path("/dev"));
    compat::mkdirs(compat::map_path("/boot"));
    // Nothing of the last boot survives in /run.
    remove_tree(compat::map_path("/run"));
    compat::mkdirs(compat::map_path("/run"));

    // The image's firmware config, once; after that an edit sticks, as on the box.
    const std::string fw = firmware_dir(id);
    if (!fw.empty() && !present(compat::map_path("/boot/config.txt"))) {
        const std::string from = compat::exe_dir() + "\\root\\sim\\firmware\\" + fw + "\\config.txt";
        if (present(from))
            CopyFileA(from.c_str(), compat::map_path("/boot/config.txt").c_str(), TRUE);
    }

    // Controllers: one the firmware has to switch on (a route's `req`) is
    // there only when its line is in effect.
    for (const pinout::Bus& bus : b.buses) {
        bool on = true;
        for (const pinout::Route& r : bus.routes)
            if (!r.req.empty() && !pinout::req_met(r.req)) on = false;
        const std::string node = compat::map_path("/dev/" + bus.dev);
        if (on && !bus.dev.empty() && !present(node)) util::write_file_atomic(node, "", 0644);
    }

    if (b.mux) write_registers(b);

    // S30pinmux: the saved assignment, or the board's defaults, at boot.
    routes::pins_apply_cli(true);
    return true;
}

void decorate(http::Response& res) {
    if (res.status.compare(0, 4, "200 ") != 0 || res.content_type.compare(0, 9, "text/html") != 0)
        return;
    // The notice, long and short. The short one is for the login screen, which
    // has no page of its own to put buttons on.
    static const std::pair<std::string, std::string> notice = [] {
        std::pair<std::string, std::string> n;
        pinout::Board b;
        if (!pinout::load(played(), b)) return n;
        const char* hub = getenv(HUB_URL);
        const std::string board = "The pages of the <strong>" + http::html_escape(b.name) + "</strong>" +
                                  (b.soc.empty() || b.soc == "-" ? "" : " (" + http::html_escape(b.soc) + ")");
        n.second =
            "<div style=\"width:100%;max-width:360px;padding:10px 12px;border:1px solid var(--warn);"
            "border-radius:8px;background:var(--card);font-size:12.5px;line-height:1.5\">"
            "<strong>Simulator.</strong> " + board +
            ", run on this PC: nothing reaches hardware.</div>\n";
        n.first =
            "<style>.sim{margin:0 0 16px;padding:10px 12px;border:1px solid var(--warn);border-radius:8px;"
            "background:var(--card);font-size:13px;line-height:1.5}"
            ".sim-acts{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:8px}"
            ".sim-acts form{margin:0}</style>\n"
            "<div class=\"sim\"><div><strong>Simulator.</strong> " + board +
            ", run on this PC: the header pads are a file, nothing reaches hardware. RAM, CPU and the "
            "adapters are this PC's; Reticulum is not started.</div>\n<div class=\"sim-acts\">"
            "<form method=\"post\" action=\"" + web::base() + "/sim/reboot\">"
            "<button type=\"submit\" class=\"btn\">Reboot board</button></form>\n"
            "<form method=\"post\" action=\"" + web::base() + "/sim/reset\" "
            "onsubmit=\"return confirm('Forget the pin assignment saved for this board and boot it again?')\">"
            "<button type=\"submit\" class=\"btn btn-danger\">Reset to defaults</button></form>\n";
        if (hub && *hub) n.first += "<a class=\"btn\" href=\"" + http::html_escape(hub) + "\">All boards</a>\n";
        n.first += "</div></div>\n";
        return n;
    }();
    if (notice.first.empty()) return;
    // The chrome's pages open with <main class="content">; the login screen
    // is one centred column that starts with <main class="login-page">.
    static const char MAIN[] = "<main class=\"content\">";
    size_t at = res.body.find(MAIN);
    if (at != std::string::npos) {
        res.body.insert(at + (sizeof MAIN - 1), "\n" + notice.first);
        return;
    }
    static const char LOGIN[] = "<main class=\"login-page\">";
    at = res.body.find(LOGIN);
    if (at != std::string::npos) res.body.insert(at + (sizeof LOGIN - 1), "\n" + notice.second);
}

bool route(const http::Request& req, http::Response& res) {
    const bool reboot = req.path == "/sim/reboot", reset = req.path == "/sim/reset";
    if (!reboot && !reset) return false;
    if (req.method != "POST") {
        res.status = "405 Method Not Allowed";
        res.headers.push_back("Allow: POST");
        res.content_type = "application/json";
        res.body = "{\"error\":\"method not allowed\"}";
        return true;
    }
    if (!session::check(req.cookie(session::COOKIE_NAME)).valid) {
        res.status = "403 Forbidden";
        res.content_type = "application/json";
        res.body = "{\"error\":\"auth required\"}";
        return true;
    }
    if (reset) DeleteFileA(compat::map_path(pinout::CONF).c_str());
    if (!boot(played())) {
        res.status = "500 Internal Server Error";
        res.content_type = "application/json";
        res.body = "{\"error\":\"no pin map for this board\"}";
        return true;
    }
    render::redirect_flash(res, web::base() + "/pins", "success",
                           reset ? "Pin assignment forgotten: the board's defaults are in effect."
                                 : "Board booted again: what waited for a reboot is applied now.");
    return true;
}

std::string device_label(const std::string& host_device) {
    pinout::Board b;
    if (!pinout::load(played(), b)) return host_device;
    std::string o = b.name + " (simulated";
    if (!b.soc.empty() && b.soc != "-") o += ", " + b.soc;
    return o + ")";
}

int hub(const Hub& h) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::printf("WSAStartup failed\n");
        return 1;
    }
    // The simulator is a tool for this machine: its boards answer admin/admin,
    // so nothing of it listens anywhere but loopback.
    _putenv_s("RNSBOX_PINOUT", maps_dir().c_str());
    std::vector<std::string> ids = pinout::list();
    if (ids.empty()) {
        std::printf("No pin maps next to rnsbox.exe (%s); rebuild it.\n", maps_dir().c_str());
        return 1;
    }
    // The boards the simulator has started from its first day keep their
    // order, and so their ports; a board added later gets the next one.
    static const char* const FIRST[] = {
        "licheerv-nano", "duo256m", "duo-s", "duomodule01-evb", "milkv-duo",
        "orangepi-r1", "rpi", "pc-x86_64",
    };
    auto rank = [](const std::string& id) {
        for (size_t i = 0; i < sizeof(FIRST) / sizeof(FIRST[0]); ++i) if (id == FIRST[i]) return i;
        return sizeof(FIRST) / sizeof(FIRST[0]);
    };
    std::stable_sort(ids.begin(), ids.end(), [&rank](const std::string& a, const std::string& b) { return rank(a) < rank(b); });

    // The page first: a taken port must not leave board processes behind.
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)h.port);
    addr.sin_addr.s_addr = htonl(0x7f000001);
    if (ls == INVALID_SOCKET || bind(ls, (sockaddr*)&addr, sizeof addr) != 0 || listen(ls, 16) != 0) {
        std::printf("Port %d is taken - is another simulator running? Close it first.\n", h.port);
        if (ls != INVALID_SOCKET) closesocket(ls);
        return 1;
    }

    const std::string sim = compat::exe_dir() + "\\sim";
    compat::mkdirs(sim);
    compat::mkdirs(sim + "\\logs");
    // One token file for every board: cookies are not scoped by port, so
    // with a file each, a login on the next board would end the last.
    const std::string tokens = sim + "\\portal.session";
    _putenv_s("RNSBOX_SESSION_FILE", tokens.c_str());
    const std::string url = "http://127.0.0.1:" + std::to_string(h.port) + "/";
    _putenv_s(HUB_URL, url.c_str());
    if (h.reset) {
        for (const std::string& id : ids) remove_tree(sim + "\\" + id);
        DeleteFileA(tokens.c_str());
    }

    // The boards die with this process, also when its window is only closed.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);

    auto kids = std::make_shared<std::vector<Kid>>();
    for (size_t i = 0; i < ids.size(); ++i) {
        Kid k;
        k.id = ids[i];
        k.port = h.port + 1 + (int)i;
        k.log = sim + "\\logs\\" + k.id + ".log";
        k.process = spawn(quote(exe_path()) + " --board " + k.id + " --root " + quote(sim + "\\" + k.id) +
                              " --listen 127.0.0.1:" + std::to_string(k.port) + " --no-rnsd",
                          k.log, job);
        kids->push_back(k);
    }

    std::printf("RNSBox board simulator\n  start page: %s\n", url.c_str());
    for (const Kid& k : *kids)
        std::printf("  %-22s %s\n", k.id.c_str(), url_of(k).c_str());
    std::printf("\n  login admin / admin - one login for every board\n"
                "  close this window or press Ctrl+C to stop\n\n");
    std::fflush(stdout);
    if (h.open_browser) ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);

    SetConsoleCtrlHandler(hub_ctrl, TRUE);
    while (!g_stop) {
        sockaddr_in peer{};
        int plen = sizeof peer;
        SOCKET c = accept(ls, (sockaddr*)&peer, &plen);
        if (c == INVALID_SOCKET) {
            if (g_stop) break;
            Sleep(20);
            continue;
        }
        std::thread(hub_client, c, std::shared_ptr<const std::vector<Kid>>(kids)).detach();
    }
    if (job) {
        TerminateJobObject(job, 0);
        CloseHandle(job);
    }
    closesocket(ls);
    WSACleanup();
    return 0;
}

}  // namespace simulate
#endif  // _WIN32
