// routes_pins.cpp — Pins tab: this board's header pinout, what can be
// connected where, and the interactive choice of which controller each group
// of pins carries. The pin maps come from pinout.h (one JSON file per board);
// this file only carries the tab: its state document and the apply path.
//
//   GET  /pins                  the page shell (the browser draws from /pins/data)
//   GET  /pins/board/<id>       a board's pin map, verbatim
//   GET  /pins/data[?board=id]  roles, saved assignment, the plan, live pads
//   POST /pins/apply            role=route fields -> pads, then the services
//   POST /pins/led              mode=... -> what the board's user LED shows
//
// Apply is one transaction in this order: refuse conflicts (nothing written),
// save pins.conf, set the pad registers, point slip.conf / rnode.conf at the
// new ports and restart them - a link left on a port that another role takes
// is switched off there. What touches the Wi-Fi bus is left for the next
// boot (see pinout.cpp); the response says so.
#include "routes.h"
#include "pinout.h"
#include "http.h"
#include "render.h"
#include "store.h"
#include "util.h"
#include "web.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>

#ifndef _WIN32
#include <signal.h>
#endif

using http::Request;
using http::Response;

namespace routes {
namespace {

typedef std::map<std::string, std::string> KV;

std::string Q(const std::string& s) { return "\"" + http::json_escape(s) + "\""; }

std::string B(bool v) { return v ? "true" : "false"; }

std::string N(long v) { return v < 0 ? "null" : std::to_string(v); }

// A "key=value" file; comments and blank lines skipped.
KV kv_file(const char* path) {
    KV out;
    std::string data = util::read_file(path, 8192);
    size_t i = 0;
    while (i <= data.size()) {
        size_t nl = data.find('\n', i);
        std::string ln = util::trim(data.substr(i, nl == std::string::npos ? std::string::npos : nl - i));
        i = (nl == std::string::npos) ? data.size() + 1 : nl + 1;
        size_t eq = ln.find('=');
        if (ln.empty() || ln[0] == '#' || eq == std::string::npos) continue;
        out[util::trim(ln.substr(0, eq))] = util::trim(ln.substr(eq + 1));
    }
    return out;
}

std::string json_obj(const KV& m) {
    std::string o = "{";
    bool first = true;
    for (const auto& e : m) {
        if (!first) o += ",";
        first = false;
        o += Q(e.first) + ":" + Q(e.second);
    }
    return o + "}";
}

std::string role_title(const std::string& id) {
    for (const auto& r : pinout::roles()) if (r.id == id) return r.title;
    return id;
}

// "the Wi-Fi module (SDIO1)" style names of the given claims.
std::string claim_labels(const pinout::Board& b, const std::vector<std::string>& ids) {
    std::string out;
    for (const auto& id : ids) {
        for (const auto& c : b.claims) {
            if (c.id != id) continue;
            if (!out.empty()) out += ", ";
            out += "the " + c.label;
        }
    }
    return out.empty() ? "a board function" : out;
}

std::string cap(std::string s) {
    if (!s.empty()) s[0] = (char)toupper((unsigned char)s[0]);
    return s;
}

// slip.conf keeps the raw flag: anything but the usual false spellings is on.
bool slip_on(const std::string& v) {
    std::string s = util::trim(v);
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return !(s.empty() || s == "no" || s == "0" || s == "false" || s == "off");
}

bool dev_present(const std::string& dev) {
    return !dev.empty() && ::access(("/dev/" + dev).c_str(), F_OK) == 0;
}

// Does the process a pid file names still exist? (The process itself is not
// checked: the helper that owns this file is the only writer.)
bool pid_alive(const char* pidfile) {
    const std::string pid = util::trim(util::read_file(pidfile, 64));
    if (pid.empty() || !std::all_of(pid.begin(), pid.end(),
                                    [](unsigned char c) { return isdigit(c) != 0; }))
        return false;
#ifdef _WIN32
    return false;       // the board simulator runs no S33led
#else
    return ::kill((pid_t)atol(pid.c_str()), 0) == 0;
#endif
}

// The header number of the pin the user LED shares, for a message.
std::string led_pin_number(const pinout::Board& b) {
    for (const auto& p : b.pins) if (p.id == b.led_pin) return std::to_string(p.n);
    return b.led_pin;
}

// The plan of what is saved, against the pads as they are now - what the
// box is running.
pinout::Plan plan_now(const pinout::Board& b) {
    std::map<std::string, long> live, boot;
    std::string err;
    if (pinout::read_mux(b, live, err)) pinout::boot_mux(b, boot);
    return pinout::plan(b, pinout::saved(b), boot, live, false);
}

// The user LED: the saved mode, else the board's own default; whether a
// route in use has its pin; and whether the helper that shows it is running -
// the last two are facts about this box.
std::string led_json(const pinout::Board& b, bool here, const pinout::Plan& p) {
    const KV conf = here ? kv_file(pinout::LED_CONF) : KV();
    std::string mode = conf.count("mode") ? conf.at("mode") : b.led_default;
    if (!pinout::led_mode_ok(mode)) mode = "off";
    return "{\"mode\":" + Q(mode) + ",\"saved\":" + B(conf.count("mode") > 0) +
           ",\"busy\":" + B(pinout::led_pin_taken(b, p)) +
           ",\"running\":" + B(here && pid_alive(pinout::LED_PID)) + "}";
}

// The role the plan routes to the UART whose device is `dev` - empty when
// this board has no such UART or no route uses it.
std::string uart_role(const pinout::Board& b, const pinout::Plan& p, const std::string& dev) {
    for (const auto& bus : b.buses)
        if (bus.kind == "uart" && "/dev/" + bus.dev == dev) {
            auto a = p.active.find(bus.key);
            return a == p.active.end() ? std::string() : a->second;
        }
    return std::string();
}

// A port carries one service. A link found still configured on a port the plan
// gives to another role is switched off there; its settings stay, so the
// Reticulum tab switches it back on where it left off.
std::string slip_release(store::SlipConfig c, const std::string& role) {
    const std::string port = c.device;
    c.enabled = "no";
    std::string err;
    if (!store::write_slip(c, err))
        return " Warning: SLIP is still enabled on " + port + ", which now carries " + role_title(role) +
               " - switch the HaLow link off on the Reticulum tab (" + err + ").";
    web::run_init("S31slip", "reload");
    halow_cache_drop();
    return "The HaLow link was enabled on " + port + ": it is switched off, the port now carries " +
           role_title(role) + ".";
}

std::string rnode_release(store::RnodeConfig c, const std::string& role) {
    const std::string port = c.device;
    c.transport = "off";
    std::string err;
    if (!store::write_rnode(c, err))
        return " Warning: the RNode still uses " + port + ", which now carries " + role_title(role) +
               " - switch the RNode off on the Reticulum tab (" + err + ").";
    if (web::run_init("S81rnode", "reload")) web::run_init("S82rnsd");
    return "The RNode was on " + port + ": it is switched off, the port now carries " + role_title(role) + ".";
}

// Keep uart.conf in step with the assignment: a port's function follows its
// role. Keys the board map does not know stay.
void sync_uart_conf(const pinout::Board& b, const pinout::Plan& p) {
    const std::string path = "/etc/rnsbox/uart.conf";
    const std::string cons = console_tty();
    KV old = kv_file(path.c_str());
    std::string o = "# UART function assignment (kept in step with the Pins tab).\n";
    for (const auto& bus : b.buses) {
        if (bus.kind != "uart") continue;
        std::string fn = "off";
        auto a = p.active.find(bus.key);
        if (a != p.active.end()) {
            if (a->second == "halow") fn = "slip";
            else if (a->second == "rnode") fn = "rnode";
            else if (a->second == "serial") fn = "custom";
        } else if (!cons.empty() && bus.dev == cons) fn = "console";
        o += bus.key + "=" + fn + "\n";
        old.erase(bus.key);
    }
    for (const auto& e : old) o += e.first + "=" + e.second + "\n";
    util::write_file_atomic(path, o, 0644);
}

// The kernel console port (ttyS0 on the SG200x boards: the boot loader bakes
// it into the command line) when a role uses it: the login on it is commented
// out of inittab (ours are marked with a leading '#'), init re-reads the file,
// and the kernel prints nothing there but emergencies. All of it comes back
// when the role leaves. Nothing is touched while the file already says so
// and the port is free.
void console_follow(const pinout::Board& b, const pinout::Plan& p) {
    const std::string cons = console_tty();
    if (cons.empty()) return;
    bool taken = false;
    for (const auto& bus : b.buses)
        if (bus.kind == "uart" && bus.dev == cons && p.active.count(bus.key)) taken = true;
    const std::string on = cons + "::respawn:";
    const std::string off = "#" + on;
    const std::string data = util::read_file("/etc/inittab", 65536);
    std::string out;
    bool changed = false;
    size_t i = 0;
    while (i < data.size()) {
        size_t e = data.find('\n', i);
        if (e == std::string::npos) e = data.size();
        std::string ln = data.substr(i, e - i);
        const bool nl = e < data.size();
        i = nl ? e + 1 : e;
        if (!taken && ln.compare(0, off.size(), off) == 0) { ln = ln.substr(1); changed = true; }
        else if (taken && ln.compare(0, on.size(), on) == 0) { ln = "#" + ln; changed = true; }
        out += ln;
        if (nl) out += '\n';
    }
    if (!changed && !taken) return;
    if (changed) {
        if (!util::write_file_atomic("/etc/inittab", out, 0644)) return;
#ifndef _WIN32
        ::kill(1, SIGHUP);
#endif
    }
    // Every boot: S02klog has just raised the console level again.
    util::run({"/bin/busybox", "dmesg", "-n", taken ? "1" : "4"}, "", 3);
}

// The whole tab state in one document. `here` is false for a reference view
// of another board: no live registers, no device nodes, no service config.
std::string state_json(const pinout::Board& b, bool here, const std::string& message) {
    const KV assign = pinout::saved(b);
    std::map<std::string, long> live, boot;
    std::string err;
    bool regs = here && pinout::read_mux(b, live, err);
    if (regs) pinout::boot_mux(b, boot);
    const pinout::Plan p = pinout::plan(b, assign, boot, live, false);
    const KV status = here ? kv_file(pinout::STATUS) : KV();
    const std::string current = pinout::detect();

    std::string o = "{\"ok\":true,\"current\":" + Q(current) + ",\"board\":" + Q(b.id) +
                    ",\"here\":" + B(here) + ",\"model\":" + Q(pinout::model_string()) +
                    ",\"mux_readable\":" + B(!b.mux || regs);
    if (!err.empty()) o += ",\"mux_error\":" + Q(err);

    o += ",\"boards\":[";
    const std::vector<std::string> ids = pinout::list();
    for (size_t i = 0; i < ids.size(); ++i) {
        pinout::Board x;
        if (!pinout::load(ids[i], x)) continue;
        if (i) o += ",";
        o += "{\"id\":" + Q(x.id) + ",\"name\":" + Q(x.name) + "}";
    }
    o += "]";

    o += ",\"roles\":[";
    bool first = true;
    for (const auto& r : pinout::roles()) {
        if (!first) o += ",";
        first = false;
        o += "{\"id\":" + Q(r.id) + ",\"title\":" + Q(r.title) + ",\"kind\":" + Q(r.kind) +
             ",\"what\":" + Q(r.what) + ",\"param\":" + Q(r.param) + "}";
    }
    o += "]";
    o += ",\"saved\":" + json_obj(assign);

    // A role is pending while the pads it needs are not the ones in effect:
    // the status file (what pins-apply last did) still names another route.
    KV pending;
    if (here && !status.empty())
        for (const auto& r : pinout::roles()) {
            auto s = status.find(r.id);
            std::string have = s == status.end() ? "none" : s->second;
            if (have != assign.at(r.id)) pending[r.id] = have;
        }
    o += ",\"applied\":" + json_obj(status) + ",\"pending\":" + json_obj(pending);

    o += ",\"plan\":{";
    o += "\"pick\":" + json_obj(p.pick);
    o += ",\"active\":" + json_obj(p.active);
    o += ",\"reboot\":" + B(p.reboot) + ",\"displaced\":[";
    for (size_t i = 0; i < p.displaced.size(); ++i) o += (i ? "," : "") + Q(p.displaced[i]);
    o += "],\"released\":[";
    for (size_t i = 0; i < p.released.size(); ++i) o += (i ? "," : "") + Q(p.released[i]);
    o += "],\"problems\":[";
    for (size_t i = 0; i < p.problems.size(); ++i) {
        const pinout::Problem& q = p.problems[i];
        if (i) o += ",";
        o += "{\"role\":" + Q(q.role) + ",\"route\":" + Q(q.route) + ",\"text\":" + Q(q.text) + "}";
    }
    o += "],\"pins\":{";
    first = true;
    for (const pinout::Step& s : p.steps) {
        if (!first) o += ",";
        first = false;
        o += Q(s.pin) + ":{\"want\":" + N(s.want) + ",\"have\":" + N(s.have) +
             ",\"fn\":" + Q(s.fn) + ",\"role\":" + Q(s.role) + ",\"route\":" + Q(s.route) +
             ",\"deferred\":" + B(s.deferred) + "}";
    }
    o += "}}";

    o += ",\"devices\":{";
    first = true;
    std::string reqs;
    for (const auto& bus : b.buses) {
        if (!here) break;
        if (!first) o += ",";
        first = false;
        o += Q("/dev/" + bus.dev) + ":" + B(dev_present(bus.dev));
        for (const auto& r : bus.routes) {
            if (r.req.empty()) continue;
            reqs += (reqs.empty() ? "" : ",") + std::string("{") + "\"route\":" + Q(r.id) +
                    ",\"line\":" + Q(r.req) + ",\"met\":" + B(pinout::req_met(r.req)) + "}";
        }
    }
    o += "},\"reqs\":[" + reqs + "]";

    o += ",\"config\":{";
    if (here) {
        store::SlipConfig sl = store::read_slip();
        store::RnodeConfig rn = store::read_rnode();
        const std::string cons = console_tty();
        o += "\"console\":" + Q(cons.empty() ? "" : "/dev/" + cons) +
             ",\"slip_device\":" + Q(sl.device) + ",\"slip_enabled\":" + B(slip_on(sl.enabled)) +
             ",\"slip_baud\":" + Q(sl.baud) +
             ",\"rnode_transport\":" + Q(rn.transport) + ",\"rnode_device\":" + Q(rn.device) +
             ",\"uart_conf\":" + json_obj(kv_file("/etc/rnsbox/uart.conf"));
    }
    o += "}";
    if (b.led) o += ",\"led\":" + led_json(b, here, p);

    o += ",\"message\":" + Q(message) + "}";
    return o;
}

}  // namespace

void pins_page(const Request& req, Response& res) {
    if (!web::require_auth(req, res, false)) return;
    std::string h = render::page_file("pins");
    h = web::replace_all(h, "__BASE__", web::base());
    res.body = render::layout(req, res, "Pins", "pins", h);
}

void pins_board(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    const std::string prefix = "/pins/board/";
    std::string id = req.path.size() > prefix.size() ? req.path.substr(prefix.size()) : std::string();
    // Only a board the directory lists: the id never becomes a path.
    const std::vector<std::string> ids = pinout::list();
    if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
        res.status = "404 Not Found";
        res.content_type = "application/json";
        res.body = "{\"error\":\"no such board\"}";
        return;
    }
    res.content_type = "application/json";
    res.headers.push_back("Cache-Control: no-store");
    res.body = util::read_file(pinout::dir() + "/" + id + ".json", 256 * 1024);
}

void pins_data(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    res.content_type = "application/json";
    res.headers.push_back("Cache-Control: no-store");
    const std::string current = pinout::detect();
    const std::string want = util::trim(req.a("board"));
    const std::vector<std::string> ids = pinout::list();
    const std::string id = std::find(ids.begin(), ids.end(), want) != ids.end() ? want : current;
    pinout::Board b;
    if (id.empty() || !pinout::load(id, b)) {
        web::json_err(res, "no pin map for this board", "404 Not Found");
        return;
    }
    res.body = state_json(b, id == current, "");
}

bool led_store(const std::string& mode);

void pins_apply(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    res.content_type = "application/json";
    res.headers.push_back("Cache-Control: no-store");
    const std::string id = pinout::detect();
    pinout::Board b;
    if (id.empty() || !pinout::load(id, b)) {
        web::json_err(res, "this board has no pin map", "404 Not Found");
        return;
    }

    // The posted assignment: every role the form names, the saved one for the
    // rest, and nothing but routes this board really has.
    KV want = pinout::saved(b);
    std::map<std::string, long> live, boot;
    std::string err;
    if (pinout::read_mux(b, live, err)) pinout::boot_mux(b, boot);
    // Whether a route has the pin of the user LED before and after the change.
    const bool led_was = pinout::led_pin_taken(b, pinout::plan(b, want, boot, live, false));
    for (const auto& r : pinout::roles()) {
        std::string v = util::trim(req.f(r.id.c_str()));
        if (v.empty()) continue;
        if (v != "none" && !pinout::find_bus(b, v)) {
            web::json_err(res, "unknown route " + v);
            return;
        }
        want[r.id] = v;
    }

    // Conflicts are refused before anything is written.
    pinout::Plan p = pinout::plan(b, want, boot, live, false);
    if (!p.problems.empty()) {
        web::json_err(res, role_title(p.problems[0].role) + ": " + p.problems[0].text);
        return;
    }

    std::string conf =
        "# Which route (a group of header pins) each role uses; see the Pins tab.\n"
        "# Applied by S30pinmux at boot and by the portal after a change.\n";
    for (const auto& r : pinout::roles()) conf += r.id + "=" + want[r.id] + "\n";
    if (!util::write_file_atomic(pinout::CONF, conf, 0644)) {
        web::json_err(res, std::string("could not write ") + pinout::CONF);
        return;
    }
    std::string log;
    bool pads_set = true;
    if (!pinout::apply(b, want, false, log, &pads_set)) {
        web::json_err(res, "the pad registers could not be set: " + log);
        return;
    }
    sync_uart_conf(b, p);
    console_follow(b, p);

    // What is now routed, in the operator's words.
    std::string msg = "Applied.";
    for (const auto& r : pinout::roles()) {
        auto it = p.pick.find(r.id);
        if (it == p.pick.end()) continue;
        const pinout::Bus* bus = nullptr;
        const pinout::Route* rt = pinout::find_route(b, it->second, &bus);
        if (!bus || !rt) continue;
        msg += " " + role_title(r.id) + " on " + bus->title + " (" + rt->label + ", /dev/" + bus->dev + ").";
    }

    // The services follow their port: SLIP takes the HaLow route's device, the
    // RNode interface the RNode route's. A role set to none leaves its config
    // alone, except that a port carries one service: a link still configured
    // on a port another role now uses is switched off there, and one left on
    // a port that no longer reaches the header is said out loud.
    auto dev_of = [&](const char* role) -> std::string {
        auto it = p.pick.find(role);
        const pinout::Bus* bus = it == p.pick.end() ? nullptr : pinout::find_bus(b, it->second);
        return bus ? "/dev/" + bus->dev : std::string();
    };
    const std::string halow = dev_of("halow"), rnode = dev_of("rnode");
    std::string m;
    if (!halow.empty()) {
        slip_retarget(halow, m);
        if (!m.empty()) msg += " " + m;
    } else {
        store::SlipConfig sl = store::read_slip();
        if (slip_on(sl.enabled) && sl.mode != "ip") {
            const std::string who = uart_role(b, p, sl.device);
            if (!who.empty())
                msg += " " + slip_release(sl, who);
            else if (sl.device.rfind("/dev/tty", 0) == 0)
                msg += " Warning: SLIP is still configured on " + sl.device +
                       ", which no longer reaches the header - pick a route for the HaLow modem or move the link.";
        }
    }
    m.clear();
    if (!rnode.empty()) {
        rnode_retarget(rnode, m);
        if (!m.empty()) msg += " " + m;
    } else {
        store::RnodeConfig rn = store::read_rnode();
        if (rn.transport == "usb" && rn.device != "auto") {
            const std::string who = uart_role(b, p, rn.device);
            if (!who.empty())
                msg += " " + rnode_release(rn, who);
            else if (rn.device.rfind("/dev/tty", 0) == 0)
                msg += " Warning: the RNode still uses " + rn.device +
                       ", which no longer reaches the header - pick a route for it or move it to USB.";
        }
    }
    if (!pads_set) {
        std::string e;
        std::map<std::string, long> none;
        pinout::read_mux(b, none, e);
        msg += " The pad registers could not be reached here (" + e +
               "): the assignment is saved and the pads are switched at the next boot.";
    } else if (p.reboot) {
        msg += " " + cap(claim_labels(b, p.displaced)) + " gives up its pads at the next boot.";
    }
    if (!p.released.empty())
        msg += " " + cap(claim_labels(b, p.released)) + " got its pads back: restart it (WiFi tab) or " +
               "reboot to use it again.";
    // The user LED follows its pin: a route that takes it gets it, and it
    // comes back when that route is given up (the helper puts the pad back
    // when it stops, and takes it again when it starts).
    if (b.led) {
        const bool led_busy = pinout::led_pin_taken(b, p);
        // The LED's mode is posted with the rest of the form: it lands on Apply too.
        const std::string led = util::trim(req.f("led"));
        const bool led_set = !led_busy && pinout::led_mode_ok(led) && led_store(led);
        if (led_busy && !led_was) {
            web::run_init("S33led", "stop");
            msg += " The " + b.led_title + " shares pin " + led_pin_number(b) + " with that route: it is off while the route is in use.";
        } else if (led_set || (!led_busy && led_was)) {
            web::run_init("S33led", "restart");
            msg += led_set ? " The " + b.led_title + " now shows " + led + "."
                           : " The " + b.led_title + " is back.";
        }
    }
    res.body = state_json(b, true, msg);
}


int pins_apply_cli(bool at_boot) {
    const std::string id = pinout::detect();
    pinout::Board b;
    if (id.empty() || !pinout::load(id, b)) {
        std::fprintf(stderr, "pins-apply: no pin map for this board (%s); nothing to do\n",
                     pinout::model_string().c_str());
        return 0;   // a board without a map is not a failed boot
    }
    std::string log;
    std::map<std::string, long> none;
    const pinout::Plan p = pinout::plan(b, pinout::saved(b), none, none, true);
    bool ok = pinout::apply(b, pinout::saved(b), at_boot, log);
    sync_uart_conf(b, p);
    console_follow(b, p);
    std::fputs(log.c_str(), stdout);
    return ok ? 0 : 1;
}

void pins_led(const Request& req, Response& res) {
    if (!web::require_auth(req, res, true)) return;
    res.content_type = "application/json";
    res.headers.push_back("Cache-Control: no-store");
    const std::string id = pinout::detect();
    pinout::Board b;
    if (id.empty() || !pinout::load(id, b) || !b.led) {
        web::json_err(res, "this board has no user LED", "404 Not Found");
        return;
    }
    const std::string mode = util::trim(req.f("mode"));
    if (!pinout::led_mode_ok(mode)) {
        web::json_err(res, "unknown LED mode " + mode);
        return;
    }
    if (pinout::led_pin_taken(b, plan_now(b))) {
        web::json_err(res, "the " + b.led_title + " shares pin " + led_pin_number(b) +
                              " with a route that is in use - set that device to Not used first");
        return;
    }
    if (!led_store(mode)) {
        web::json_err(res, std::string("could not write ") + pinout::LED_CONF);
        return;
    }
    web::run_init("S33led", "restart");
    res.body = state_json(b, true, "LED: " + mode + ".");
}

// The LED's mode in its file, nothing else: which LED it is and how it is
// driven stays in the board's map, which the helper reads itself.
bool led_store(const std::string& mode) {
    return util::write_file_atomic(pinout::LED_CONF,
                                   "# What the user LED of this board shows; see the Pins tab.\n"
                                   "# Shown by S33led (the led.py helper) at boot and after a change.\n"
                                   "mode=" + mode + "\n",
                                   0644);
}

int led_map_cli() {
    const std::string map = pinout::led_map();
    if (map.empty()) return 1;
    std::puts(map.c_str());
    return 0;
}

}  // namespace routes
