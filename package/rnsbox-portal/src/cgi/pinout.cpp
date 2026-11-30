// pinout.cpp — board pin maps, the role -> route planner and the pad-mux
// writer. See pinout.h for the model.
#include "pinout.h"
#include "json.h"
#include "util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <cstdint>

#include <dirent.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace pinout {
namespace {

// Most specific first: "Milk-V Duo" is a prefix of the Duo 256M / Duo S /
// Duo Module 01 models, so the generic entry has to be tried last. A board
// file that is not listed here is matched after these, by file name.
const char* const PRIORITY[] = {
    "licheerv-nano", "duo256m", "duo-s", "duomodule01-evb",
    "milkv-duo", "orangepi-r1-plus-lts", "orangepi-r1", "rpi", "pc-x86_64",
};

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string jstr(const json::Value& o, const char* key) {
    const json::Value* v = o.find(key);
    return (v && v->is_string()) ? v->str : std::string();
}

long jnum(const json::Value& o, const char* key, long dflt) {
    const json::Value* v = o.find(key);
    return (v && v->is_number()) ? v->as_int() : dflt;
}

bool jbool(const json::Value& o, const char* key) {
    const json::Value* v = o.find(key);
    return v && v->is_bool() && v->b;
}

std::vector<std::string> jarr(const json::Value& o, const char* key) {
    std::vector<std::string> out;
    const json::Value* v = o.find(key);
    if (v && v->is_array())
        for (const auto& e : v->arr) if (e.is_string()) out.push_back(e.str);
    return out;
}

const Pin* pin_by_id(const Board& b, const std::string& id) {
    for (const auto& p : b.pins) if (p.id == id) return &p;
    return nullptr;
}

const Route* route_in(const Bus& bus, const std::string& id) {
    for (const auto& r : bus.routes) if (r.id == id) return &r;
    return nullptr;
}

const Claim* claim_of(const Board& b, const std::string& pin) {
    for (const auto& c : b.claims)
        for (const auto& p : c.pins) if (p == pin) return &c;
    return nullptr;
}

std::string role_title(const std::string& id) {
    for (const auto& r : roles()) if (r.id == id) return r.title;
    return id;
}

// A role or route id: short and made of safe bytes only, since it comes back
// from a form and goes into a config file.
bool id_ok(const std::string& s) {
    if (s.empty() || s.size() > 40) return false;
    for (unsigned char c : s)
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
    return true;
}

// Every pin some route can switch: the set the planner keeps in a defined state.
std::vector<const Pin*> routable(const Board& b) {
    std::vector<const Pin*> out;
    for (const auto& bus : b.buses)
        for (const auto& r : bus.routes)
            for (const auto& m : r.mux) {
                const Pin* p = pin_by_id(b, m.first);
                if (p && p->has_mux &&
                    std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
            }
    std::sort(out.begin(), out.end(),
              [](const Pin* a, const Pin* b2) { return a->off < b2->off; });
    return out;
}

long boot_value(const Pin& p, const std::map<std::string, long>& boot) {
    auto it = boot.find(p.id);
    return it != boot.end() ? it->second : p.boot;
}

// The pad-mux registers of one board, opened once. On the box the block is
// mapped from /dev/mem: it fits in two 4 KiB pages, and the base is
// page-aligned by hand because the first register sits mid-page. Each
// register holds the pad's function value in its low byte - the layout the
// vendor pinmux tool and the pinctrl driver both use. Windows has no /dev/mem
// (and RNSBOX_DEVMEM names a plain file for tests): there a file stands in
// for the device and an access is a seek.
struct Mapped {
    int fd = -1;
    void* base = nullptr;
    size_t len = 0;
    unsigned long delta = 0;        // register base - mapped base
    bool ok = false;
    std::string err;

    Mapped(const Board& b) {
        if (!b.mux || !b.mux_base) { err = "this board has no switchable pads"; return; }
        long maxoff = 0;
        for (const Pin& p : b.pins) if (p.has_mux) maxoff = std::max(maxoff, p.off);
        // RNSBOX_DEVMEM is a test hook (like RNSBOX_PAGES): a plain file in
        // place of the device, for exercising the register path off hardware.
        const char* mem = getenv("RNSBOX_DEVMEM");
        fd = open((mem && *mem) ? mem : "/dev/mem", O_RDWR | O_SYNC);
        if (fd < 0) {
#ifdef _WIN32
            // The default path is <root>/dev/mem: the board simulator writes it.
            err = "no pad register file under this root (start the board with --board)";
#else
            err = "cannot open /dev/mem (kernel without CONFIG_DEVMEM?)";
#endif
            return;
        }
#ifndef _WIN32
        long page = sysconf(_SC_PAGESIZE);
        if (page <= 0) page = 4096;
        unsigned long start = b.mux_base & ~((unsigned long)page - 1);
        delta = b.mux_base - start;
        len = delta + (size_t)maxoff + 4;
        base = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)start);
        if (base == MAP_FAILED) { base = nullptr; err = "cannot map the pad-mux registers"; return; }
#else
        delta = b.mux_base;
        len = (size_t)maxoff + 4;
#endif
        ok = true;
    }
    ~Mapped() {
#ifndef _WIN32
        if (base) munmap(base, len);
#endif
        if (fd >= 0) close(fd);
    }
    Mapped(const Mapped&) = delete;
    Mapped& operator=(const Mapped&) = delete;
    // 32-bit accesses only: the registers are 4 bytes apart, and a wider
    // access at a 4-byte-aligned address would be misaligned on RISC-V.
    uint32_t get(const Pin& p) const {
#ifndef _WIN32
        return *(const volatile uint32_t*)((const char*)base + delta + (size_t)p.off) & 0xffu;
#else
        return word(p.off) & 0xffu;
#endif
    }
    void set(const Pin& p, long v) {
#ifndef _WIN32
        volatile uint32_t* r = (volatile uint32_t*)((char*)base + delta + (size_t)p.off);
        *r = (*r & ~0xffu) | ((uint32_t)v & 0xffu);
#else
        uint32_t r = (word(p.off) & ~0xffu) | ((uint32_t)v & 0xffu);
        if (_lseeki64(fd, (__int64)((unsigned long long)delta + (unsigned long long)p.off), SEEK_SET) >= 0)
            (void)_write(fd, &r, sizeof r);
#endif
    }
#ifdef _WIN32
    // One register of the file-backed block; 0 where the file ends before it.
    uint32_t word(long off) const {
        uint32_t v = 0;
        if (_lseeki64(fd, (__int64)((unsigned long long)delta + (unsigned long long)off), SEEK_SET) < 0)
            return 0;
        if (_read(fd, &v, sizeof v) != sizeof v) return 0;
        return v;
    }
#endif
};

void write_kv(const char* path, const std::vector<std::pair<std::string, std::string>>& kv,
              const char* head) {
    std::string o = std::string("# ") + head + "\n";
    for (const auto& e : kv) o += e.first + "=" + e.second + "\n";
    util::write_file_atomic(path, o, 0644);
}

// A "key=value" file; comments and blank lines skipped.
std::map<std::string, std::string> read_kv(const char* path) {
    std::map<std::string, std::string> out;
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

}  // namespace

const std::vector<Role>& roles() {
    static const std::vector<Role> R = {
        {"halow", "HaLow modem (SLIP)", "uart",
         "The 802.11ah modem link: SLIP on a serial port, 2 000 000 baud by default "
         "(the RNode HaLow firmware default).", "baud"},
        {"rnode", "RNode LoRa (UART)", "uart",
         "An RNode that speaks KISS on its serial port instead of USB: TX of the board "
         "to RX of the modem, RX to TX, GND to GND. 115200 8N1.", "baud"},
        {"lora", "LoRa chip (SPI)", "spi",
         "A generic SPI master for a bare SX127x/SX126x-class radio. Reticulum has no "
         "SPI radio interface: the chip needs a KISS bridge (or an MCU running RNode "
         "firmware) to be of use.", "hz"},
        {"i2c", "I2C bus", "i2c",
         "A bus for sensors and peripherals: 3.3 V logic, 100 kHz by default.", "khz"},
        {"serial", "Spare serial port", "uart",
         "One more UART for a service of your own. Configure it under Settings -> UART.", "baud"},
    };
    return R;
}

bool led_mode_ok(const std::string& mode) {
    for (const char* m : LED_MODES) if (mode == m) return true;
    return false;
}

bool led_pin_taken(const Board& b, const Plan& p) {
    if (b.led_pin.empty()) return false;
    for (const auto& r : p.pick) {
        if (r.second == "none") continue;
        const Route* rt = find_route(b, r.second);
        if (!rt) continue;
        for (const auto& s : rt->sig) if (s.second == b.led_pin) return true;
        if (rt->mux.count(b.led_pin)) return true;
    }
    return false;
}

std::string led_map() {
    const std::string id = detect();
    Board b;
    if (id.empty() || !load(id, b) || !b.led) return std::string();
    // The plan of the saved assignment, as S30pinmux has just applied it.
    std::map<std::string, long> live, boot;
    std::string err;
    if (read_mux(b, live, err)) boot_mux(b, boot);
    if (led_pin_taken(b, plan(b, saved(b), boot, live, false))) return std::string();
    return dir() + "/" + id + ".json";
}

std::string dir() {
    const char* e = getenv("RNSBOX_PINOUT");
    return (e && *e) ? std::string(e) : std::string("/usr/share/rnsbox-portal/pinout");
}

std::vector<std::string> list() {
    std::vector<std::string> out;
    const size_t N = sizeof(PRIORITY) / sizeof(PRIORITY[0]);
    for (size_t i = 0; i < N; ++i)
        if (::access((dir() + "/" + PRIORITY[i] + ".json").c_str(), 0) == 0)
            out.push_back(PRIORITY[i]);
    // Anything else in the directory (a board added later) comes last, by name.
    std::vector<std::string> extra;
    if (DIR* d = opendir(dir().c_str())) {
        while (struct dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() <= 5 || n.rfind(".json") != n.size() - 5) continue;
            n.resize(n.size() - 5);
            if (id_ok(n) && std::find(out.begin(), out.end(), n) == out.end() &&
                std::find(extra.begin(), extra.end(), n) == extra.end())
                extra.push_back(n);
        }
        closedir(d);
    }
    std::sort(extra.begin(), extra.end());
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

bool load(const std::string& id, Board& b) {
    if (!id_ok(id)) return false;
    std::string text = util::read_file(dir() + "/" + id + ".json", 256 * 1024);
    json::Value root;
    std::string err;
    if (text.empty() || !json::parse(text, root, err) || !root.is_object()) return false;
    Board out;
    out.id = jstr(root, "id");
    if (out.id != id) return false;
    out.name = jstr(root, "name");
    out.soc = jstr(root, "soc");
    out.logic = jstr(root, "logic");
    out.match = jarr(root, "match");
    out.images = jarr(root, "images");
    out.notes = jarr(root, "notes");
    // The user LED: its description stays in the file for the helper (led.py)
    // and the page; the portal only needs to know that there is one.
    if (const json::Value* l = root.find("led"); l && l->is_object()) {
        out.led = true;
        out.led_default = jstr(*l, "default");
        out.led_title = jstr(*l, "title");
        out.led_pin = jstr(*l, "pin");
    }
    const std::string m = jstr(root, "mux");
    if (!m.empty()) { out.mux = true; out.mux_base = strtoul(m.c_str(), nullptr, 0); }

    if (const json::Value* h = root.find("headers"); h && h->is_array()) {
        for (const auto& e : h->arr) {
            if (!e.is_object()) continue;
            Header x;
            x.id = jstr(e, "id");
            x.title = jstr(e, "title");
            x.layout = jstr(e, "layout");
            x.count = (int)jnum(e, "count", 0);
            if (const json::Value* ps = e.find("pins"); ps && ps->is_array())
                for (const auto& n : ps->arr) if (n.is_number()) x.pins.push_back((int)n.as_int());
            out.headers.push_back(x);
        }
    }
    if (const json::Value* h = root.find("pins"); h && h->is_array()) {
        for (const auto& e : h->arr) {
            if (!e.is_object()) continue;
            Pin p;
            p.id = jstr(e, "id");
            p.h = jstr(e, "h");
            p.n = (int)jnum(e, "n", 0);
            p.name = jstr(e, "name");
            p.pad = jstr(e, "pad");
            p.off = jnum(e, "off", -1);
            p.boot = jnum(e, "boot", -1);
            p.pwr = lower(jstr(e, "pwr"));
            p.use = jstr(e, "use");
            p.note = jstr(e, "note");
            p.other = jstr(e, "other");
            p.alts = jarr(e, "alts");
            if (const json::Value* f = e.find("fns"); f && f->is_object())
                for (const auto& kv : f->obj)
                    if (kv.second.is_number()) p.fns[kv.first] = kv.second.as_int();
            p.has_mux = !p.pad.empty() && p.off >= 0 && !p.fns.empty();
            out.pins.push_back(p);
        }
    }
    if (const json::Value* h = root.find("buses"); h && h->is_object()) {
        for (const auto& kv : h->obj) {
            if (!kv.second.is_object()) continue;
            const json::Value& e = kv.second;
            Bus bus;
            bus.key = kv.first;
            bus.kind = jstr(e, "kind");
            bus.dev = jstr(e, "dev");
            bus.title = jstr(e, "title");
            bus.note = jstr(e, "note");
            bus.baud = jnum(e, "baud", 0);
            bus.hz = jnum(e, "hz", 0);
            bus.khz = jnum(e, "khz", 0);
            if (const json::Value* rs = e.find("routes"); rs && rs->is_array()) {
                for (const auto& r : rs->arr) {
                    if (!r.is_object()) continue;
                    Route rt;
                    rt.id = jstr(r, "id");
                    rt.label = jstr(r, "label");
                    rt.note = jstr(r, "note");
                    rt.req = jstr(r, "req");
                    if (const json::Value* s = r.find("sig"); s && s->is_object())
                        for (const auto& x : s->obj) if (x.second.is_string()) rt.sig[x.first] = x.second.str;
                    if (const json::Value* s = r.find("mux"); s && s->is_object())
                        for (const auto& x : s->obj)
                            if (x.second.is_number()) rt.mux[x.first] = x.second.as_int();
                    bus.routes.push_back(rt);
                }
            }
            out.buses.push_back(bus);
        }
    }
    if (const json::Value* h = root.find("claims"); h && h->is_array()) {
        for (const auto& e : h->arr) {
            if (!e.is_object()) continue;
            Claim c;
            c.id = jstr(e, "id");
            c.label = jstr(e, "label");
            c.pins = jarr(e, "pins");
            c.fixed = jbool(e, "fixed");
            c.reboot = e.find("reboot") ? jbool(e, "reboot") : true;
            out.claims.push_back(c);
        }
    }
    if (const json::Value* d = root.find("defaults"); d && d->is_object())
        for (const auto& kv : d->obj) if (kv.second.is_string()) out.defaults[kv.first] = kv.second.str;
    b = out;
    return true;
}

const Bus* find_bus(const Board& b, const std::string& route_id) {
    for (const auto& bus : b.buses) if (route_in(bus, route_id)) return &bus;
    return nullptr;
}

const Route* find_route(const Board& b, const std::string& route_id, const Bus** bus) {
    for (const auto& x : b.buses) {
        if (const Route* r = route_in(x, route_id)) {
            if (bus) *bus = &x;
            return r;
        }
    }
    if (bus) *bus = nullptr;
    return nullptr;
}

std::string model_string() {
    // Test hook (the same pattern as RNSBOX_PAGES): pretend to be a board.
    if (const char* e = getenv("RNSBOX_MODEL"); e && *e) return lower(e);
    std::string s = util::read_file("/proc/device-tree/model", 256);
    s += " " + util::read_file("/proc/device-tree/compatible", 512);
    for (char& c : s) if (c == '\0') c = ' ';
    return lower(util::trim(s));
}

std::string detect() {
    // RNSBOX_BOARD: this process plays that board, device tree or not.
    if (const char* e = getenv("RNSBOX_BOARD"); e && *e) {
        Board b;
        if (load(e, b)) return e;
    }
    const std::string m = model_string();
    const std::vector<std::string> ids = list();
    for (const char* want : PRIORITY) {
        if (std::find(ids.begin(), ids.end(), want) == ids.end()) continue;
        Board b;
        if (!load(want, b) || b.match.empty()) continue;
        bool all = true;
        for (const auto& w : b.match) if (m.find(w) == std::string::npos) { all = false; break; }
        if (all) return want;
    }
    // Nothing claimed the model. A PC has no device tree at all; anything
    // else gets the first board file rather than an empty tab.
    if (m.empty() && std::find(ids.begin(), ids.end(), "pc-x86_64") != ids.end()) return "pc-x86_64";
    return ids.empty() ? std::string() : ids[0];
}

bool simulated() {
#ifdef _WIN32
    const char* e = getenv("RNSBOX_BOARD");
    return e && *e;
#else
    return false;
#endif
}

bool req_met(const std::string& line) {
    static const char* const FILES[] = {"/boot/config.txt", "/boot/firmware/config.txt"};
    for (const char* f : FILES) {
        std::string data = util::read_file(f, 64 * 1024);
        size_t i = 0;
        while (i <= data.size()) {
            size_t nl = data.find('\n', i);
            std::string ln = util::trim(data.substr(i, nl == std::string::npos ? std::string::npos : nl - i));
            i = (nl == std::string::npos) ? data.size() + 1 : nl + 1;
            if (ln.compare(0, line.size(), line) == 0) return true;
        }
    }
    return false;
}

std::map<std::string, std::string> read_conf() {
    std::map<std::string, std::string> out;
    std::string data = util::read_file(CONF, 4096);
    size_t i = 0;
    while (i <= data.size()) {
        size_t nl = data.find('\n', i);
        std::string ln = util::trim(data.substr(i, nl == std::string::npos ? std::string::npos : nl - i));
        i = (nl == std::string::npos) ? data.size() + 1 : nl + 1;
        size_t eq = ln.find('=');
        if (eq == std::string::npos) continue;
        std::string k = util::trim(ln.substr(0, eq)), v = util::trim(ln.substr(eq + 1));
        bool known = false;
        for (const auto& r : roles()) if (r.id == k) known = true;
        if (known && id_ok(v)) out[k] = v;
    }
    return out;
}

std::map<std::string, std::string> defaults(const Board& b) {
    std::map<std::string, std::string> out;
    for (const auto& r : roles()) {
        std::string v = "none";
        auto it = b.defaults.find(r.id);
        if (it != b.defaults.end() && find_bus(b, it->second)) v = it->second;
        out[r.id] = v;
    }
    return out;
}

std::map<std::string, std::string> saved(const Board& b) {
    std::map<std::string, std::string> out = defaults(b);
    if (::access(CONF, 0) != 0) return out;
    std::map<std::string, std::string> f = read_conf();
    for (const auto& e : f) out[e.first] = find_bus(b, e.second) ? e.second : "none";
    return out;
}

std::vector<std::string> routed_uarts() {
    std::vector<std::string> out;
    const std::string id = detect();
    Board b;
    if (id.empty() || !load(id, b)) return out;
    const std::map<std::string, long> none;
    const Plan p = plan(b, saved(b), none, none, true);
    for (const auto& bus : b.buses) {
        if (bus.kind != "uart") continue;
        auto a = p.active.find(bus.key);
        if (a != p.active.end() && (a->second == "rnode" || a->second == "serial"))
            out.push_back("/dev/" + bus.dev);
    }
    return out;
}

Plan plan(const Board& b, const std::map<std::string, std::string>& assign,
          const std::map<std::string, long>& boot,
          const std::map<std::string, long>& live, bool at_boot) {
    Plan pl;
    pl.mux_ok = !live.empty() || !b.mux;
    std::map<std::string, std::string> owner;       // pin id -> role

    // 1. Bind roles to routes, in priority order; a route loses its pin only
    //    to the board (fixed claims) or to a role that came first.
    for (const auto& r : roles()) {
        auto it = assign.find(r.id);
        std::string rid = (it == assign.end()) ? "none" : it->second;
        if (rid.empty() || rid == "none") continue;
        const Bus* bus = find_bus(b, rid);
        if (!bus || bus->kind != r.kind) {
            pl.problems.push_back({r.id, rid, "this board has no " + r.title + " route " + rid});
            continue;
        }
        const Route* rt = route_in(*bus, rid);
        auto used = pl.active.find(bus->key);
        if (used != pl.active.end()) {
            pl.problems.push_back({r.id, rid, bus->title + " is already taken by " + role_title(used->second) +
                                           " - pick another " + bus->title + " route"});
            continue;
        }
        const Pin *fixed = nullptr, *taken = nullptr;
        std::string taken_by;
        for (const auto& s : rt->sig) {
            const Pin* p = pin_by_id(b, s.second);
            if (!p) continue;
            const Claim* c = claim_of(b, p->id);
            if (c && c->fixed) fixed = p;
            auto o = owner.find(p->id);
            if (o != owner.end()) { taken = p; taken_by = o->second; }
        }
        if (fixed) {
            const Claim* c = claim_of(b, fixed->id);
            pl.problems.push_back({r.id, rid, "pin " + std::to_string(fixed->n) + " (" + fixed->name +
                                           ") is held by the board: " + (c ? c->label : "a fixed function")});
            continue;
        }
        if (taken) {
            pl.problems.push_back({r.id, rid, "shares pin " + std::to_string(taken->n) + " (" + taken->name +
                                           ") with " + role_title(taken_by)});
            continue;
        }
        pl.pick[r.id] = rid;
        pl.active[bus->key] = r.id;
        for (const auto& s : rt->sig) owner[s.second] = r.id;
        // A board function (the Wi-Fi bus) that this route takes pads from.
        for (const auto& c : b.claims) {
            if (c.fixed) continue;
            bool shares = false;
            for (const auto& s : rt->sig)
                if (std::find(c.pins.begin(), c.pins.end(), s.second) != c.pins.end()) shares = true;
            if (shares && std::find(pl.displaced.begin(), pl.displaced.end(), c.id) == pl.displaced.end())
                pl.displaced.push_back(c.id);
        }
    }

    // 2. Target function of every routable pad: the route's, else its boot value.
    std::map<std::string, long> want;
    std::map<std::string, std::pair<std::string, std::string>> why;   // pin -> role, route
    for (const auto& pr : pl.pick) {
        const Bus* bus = find_bus(b, pr.second);
        const Route* rt = bus ? route_in(*bus, pr.second) : nullptr;
        if (!rt) continue;
        for (const auto& m : rt->mux) { want[m.first] = m.second; why[m.first] = {pr.first, pr.second}; }
    }
    for (const Pin* p : routable(b)) {
        if (want.count(p->id)) continue;
        long bv = boot_value(*p, boot);
        if (bv >= 0) want[p->id] = bv;
    }

    // 3. Diff against the live registers. Pads of a boot-only claim (the
    //    Wi-Fi bus) are not touched while the system runs: the kernel side
    //    needs a clean start to let go of them, or to take them back.
    for (const auto& w : want) {
        const Pin* p = pin_by_id(b, w.first);
        if (!p) continue;
        Step s;
        s.pin = p->id;
        if (why.count(p->id)) { s.role = why[p->id].first; s.route = why[p->id].second; }
        s.want = w.second;
        auto lv = live.find(p->id);
        s.have = (lv != live.end()) ? lv->second : -1;
        s.fn = fn_at(*p, s.want);
        const Claim* c = claim_of(b, p->id);
        if (!at_boot && c && c->reboot && s.want != s.have) {
            // Taking the pads waits for a boot; giving them back is safe now,
            // the owner (the Wi-Fi bus) only has to be started again. Nothing
            // is known about a pad whose register could not be read.
            long bv = boot_value(*p, boot);
            if (s.want != bv || bv < 0) { s.deferred = true; pl.reboot = true; }
            else if (s.have >= 0) {
                if (std::find(pl.released.begin(), pl.released.end(), c->id) == pl.released.end())
                    pl.released.push_back(c->id);
            }
        }
        pl.steps.push_back(s);
    }
    return pl;
}

std::string fn_at(const Pin& p, long v) {
    if (v < 0) return "";
    for (const auto& f : p.fns) if (f.second == v) return f.first;
    return "function " + std::to_string(v);
}

bool read_mux(const Board& b, std::map<std::string, long>& live, std::string& err) {
    live.clear();
    Mapped m(b);
    if (!m.ok) { err = m.err; return false; }
    for (const Pin* p : routable(b)) live[p->id] = (long)m.get(*p);
    return true;
}

bool boot_mux(const Board& b, std::map<std::string, long>& boot) {
    boot.clear();
    if (!b.mux) return false;
    for (const auto& e : read_kv(BOOT)) boot[e.first] = strtol(e.second.c_str(), nullptr, 10);
    if (!boot.empty()) return true;
    // First look since boot: whatever the registers hold now is the boot state
    // (the reset values plus what the device tree claimed).
    std::map<std::string, long> live;
    std::string err;
    if (!read_mux(b, live, err)) return false;
    std::vector<std::pair<std::string, std::string>> kv;
    for (const auto& e : live) kv.push_back({e.first, std::to_string(e.second)});
    write_kv(BOOT, kv, "Pad function values as left by the kernel at boot; kept by rnsbox-portal pins-apply.");
    boot = live;
    return true;
}

bool write_mux(const Board& b, const std::vector<Step>& steps, std::string& err) {
    Mapped m(b);
    if (!m.ok) { err = m.err; return false; }
    for (const Step& s : steps) {
        if (s.deferred || s.want < 0 || s.want == s.have) continue;
        const Pin* p = pin_by_id(b, s.pin);
        if (p && p->has_mux) m.set(*p, s.want);
    }
    return true;
}

bool apply(const Board& b, const std::map<std::string, std::string>& assign,
           bool at_boot, std::string& log, bool* pads_set) {
    std::map<std::string, long> live, boot;
    std::string err;
    bool regs = read_mux(b, live, err);
    if (regs) boot_mux(b, boot);
    else if (b.mux) log += "pad registers unreadable (" + err + "); using the board table only\n";

    Plan pl = plan(b, assign, boot, live, at_boot);
    if (b.mux && !regs) {
        // Nothing can be switched on this running system: every routed pad
        // waits for a boot with a kernel that exposes /dev/mem.
        for (Step& s : pl.steps)
            if (!s.role.empty()) s.deferred = true;
        pl.released.clear();
        pl.reboot = !pl.pick.empty();
    }
    for (const auto& p : pl.problems) log += role_title(p.role) + " not routed: " + p.text + "\n";
    bool written = !b.mux;
    if (regs) {
        if (!write_mux(b, pl.steps, err)) {
            log += "pad mux write failed: " + err + "\n";
            if (pads_set) *pads_set = false;
            return false;
        }
        written = true;
        size_t n = 0, d = 0;
        for (const Step& s : pl.steps) {
            if (s.deferred) ++d;
            else if (s.want != s.have && s.want >= 0) ++n;
        }
        log += std::to_string(n) + " pad(s) set" + (d ? ", " + std::to_string(d) + " wait for the next boot" : "") + "\n";
    }
    if (pads_set) *pads_set = written;
    for (const auto& r : pl.pick) log += role_title(r.first) + " -> " + r.second + "\n";
    if (pl.reboot && !at_boot) log += "a reboot is needed for the full assignment\n";
    if (b.buses.empty() && b.claims.empty()) return pl.problems.empty();   // nothing to report on

    // STATUS says which roles are in effect and which board functions are
    // off; S35wifi reads the Wi-Fi line before it loads the radio driver. A
    // role whose pads are still waiting for the boot is reported as what is
    // in effect now (the previous status, else nothing), so the Pins tab can
    // tell "saved, not yet applied" from "applied".
    std::map<std::string, std::string> prev = read_kv(STATUS);
    std::vector<std::pair<std::string, std::string>> kv;
    kv.push_back({"applied", at_boot ? "boot" : "live"});
    for (const auto& r : roles()) {
        auto it = pl.pick.find(r.id);
        std::string v = it == pl.pick.end() ? "none" : it->second;
        if (it != pl.pick.end() && !at_boot) {
            for (const Step& s : pl.steps) {
                if (s.role != r.id || !s.deferred) continue;
                auto p = prev.find(r.id);
                v = p == prev.end() ? "none" : p->second;
                break;
            }
        }
        kv.push_back({r.id, v});
    }
    for (const auto& c : b.claims) {
        bool off = std::find(pl.displaced.begin(), pl.displaced.end(), c.id) != pl.displaced.end();
        if (off && !at_boot) {
            // Live: the pads were only left alone when the change is still pending.
            bool pending = false;
            for (const Step& s : pl.steps)
                if (s.deferred && claim_of(b, s.pin) == &c) pending = true;
            kv.push_back({c.id, pending ? "pending" : "off"});
        } else {
            kv.push_back({c.id, off ? "off" : "on"});
        }
    }
    write_kv(STATUS, kv, "Applied pin assignment; written by rnsbox-portal pins-apply.");
    return pl.problems.empty();
}

}  // namespace pinout
