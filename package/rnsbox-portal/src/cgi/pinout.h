// pinout.h — header pin maps, the role -> route planner and the pad-mux writer.
//
// One JSON file per physical board lives in /usr/share/rnsbox-portal/pinout/
// (env RNSBOX_PINOUT overrides the directory): the header pins, every pad's
// functions, the routes a controller can take to the header and the pads the
// board itself claims (console, Wi-Fi, LEDs). The same file feeds three users,
// so no board needs code of its own:
//   * the Pins tab (what goes where, which choice is free),
//   * Settings -> UART (which ports reach the header),
//   * `rnsbox-portal pins-apply` at boot (S30pinmux) and after a change.
//
// A route is one way to bring a controller to the header: the pins it uses and
// the function each of their pads must carry. A role (HaLow SLIP, RNode, LoRa
// over SPI, I2C, a spare serial port) is bound to a route; the planner turns
// the bindings into pad-mux writes, refusing the ones that would steal a pin
// from a fixed board function or from a higher-priority role.
#ifndef RNSBOX_PINOUT_H
#define RNSBOX_PINOUT_H

#include <map>
#include <string>
#include <vector>

namespace pinout {

struct Pin {
    std::string id, h, name;         // "R6", header id, silkscreen name
    int n = 0;                       // header number
    std::string pad;                 // SoC pad name ("" = not muxable)
    long off = -1;                   // pad-mux register offset from the board base
    long boot = -1;                  // function value after a plain boot (-1 = unknown)
    bool has_mux = false;
    std::map<std::string, long> fns; // function name -> value
    std::vector<std::string> alts;   // fixed boards: what the pin can carry
    std::string pwr;                 // "" | gnd | 5v | 3v3
    std::string use, note, other;    // board use, a caveat, a non-GPIO signal
};

struct Header {
    std::string id, title, layout;   // layout: single (one column) | dual (odd/even)
    int count = 0;
    std::vector<int> pins;           // explicit numbers when they are not 1..count
};

struct Route {
    std::string id, label, req, note;
    std::map<std::string, std::string> sig;  // signal (TX, SCK ...) -> pin id
    std::map<std::string, long> mux;         // pin id -> function value
};

struct Bus {
    std::string key, kind, dev, title, note;  // kind: uart | spi | i2c
    long baud = 0, hz = 0, khz = 0;
    std::vector<Route> routes;
};

struct Claim {
    std::string id, label;
    std::vector<std::string> pins;
    bool fixed = false;              // a route may never take these pads
    bool reboot = true;              // ... only at the next boot
};

struct Board {
    std::string id, name, soc, logic;
    std::vector<std::string> match, images, notes;
    bool mux = false;                // pads are switchable at runtime
    unsigned long mux_base = 0;
    std::vector<Header> headers;
    std::vector<Pin> pins;
    std::vector<Bus> buses;
    std::vector<Claim> claims;
    std::map<std::string, std::string> defaults;  // role -> route id
    bool led = false;                // the board has a user LED (the map's `led` object)
    std::string led_default;         // its mode until the Pins tab says otherwise
    std::string led_title, led_pin;  // its name; the header pin it shares, if any
};

struct Role {
    std::string id, title, kind, what, param;
};

// The roles in priority order: on a pin clash the earlier one keeps the pin.
const std::vector<Role>& roles();

constexpr const char* CONF   = "/etc/rnsbox/pins.conf";        // role -> route
constexpr const char* STATUS = "/run/rnsbox-pins.status";      // what is applied
constexpr const char* BOOT   = "/run/rnsbox-pins.boot";        // pad values at boot

// The user LED of a board with one: what it shows is saved in LED_CONF and
// done by S33led (the led.py helper), which reads the LED's description from
// the board's map. The portal only stores and checks the mode.
constexpr const char* LED_CONF = "/etc/rnsbox/led.conf";        // mode=<one of LED_MODES>
constexpr const char* LED_PID   = "/var/run/rnsbox-led.pid";   // the helper, when it runs
constexpr const char* const LED_MODES[] = {"off", "on", "heartbeat", "traffic", "status"};
bool led_mode_ok(const std::string& mode);
// The pin map of this board when it has a user LED it may drive: its path,
// for S33led to hand to the helper. Empty otherwise.
std::string led_map();

std::string dir();                              // the JSON directory
std::vector<std::string> list();                // board ids, most specific first
bool load(const std::string& id, Board& b);     // false when absent or malformed
const Bus* find_bus(const Board& b, const std::string& route_id);
const Route* find_route(const Board& b, const std::string& route_id,
                        const Bus** bus = nullptr);

// "sipeed licheerv-nano b sophgo,sg2002" — the DT model and compatible strings.
std::string model_string();
std::string detect();                           // board id for this machine
// RNSBOX_BOARD names the board this process is to play: a test, or the
// Windows board simulator (win/simulate.cpp). detect() answers it then, and
// this says whether it is set - never so on a box, which has a device tree.
bool simulated();

// Is a firmware line (a dtparam the map names in a route's `req`) in effect?
// Read-only: the pads it switches belong to the firmware.
bool req_met(const std::string& line);

std::map<std::string, std::string> read_conf(); // pins.conf (only role= lines)
std::map<std::string, std::string> defaults(const Board& b);
// pins.conf when it exists, else the board defaults: what the next boot applies.
std::map<std::string, std::string> saved(const Board& b);
// /dev/* of the header UARTs that reach their pins for the RNode or the
// spare serial role in the saved assignment (the RNode card offers them).
std::vector<std::string> routed_uarts();

struct Step {                     // one pad-mux write
    std::string pin, role, route;
    long want = -1, have = -1;
    bool deferred = false;        // a boot-only change, left for the next boot
    std::string fn;               // name of the wanted function
};

struct Problem {                  // why a role did not get its route
    std::string role, route, text;
};

struct Plan {
    std::map<std::string, std::string> pick;    // role -> route id (accepted)
    std::map<std::string, std::string> active;  // bus key -> role using it
    std::vector<Step> steps;
    std::vector<Problem> problems;
    std::vector<std::string> displaced;         // claims the routes take over
    std::vector<std::string> released;          // boot-only claims given back live
    bool reboot = false;                        // something waits for a reboot
    bool mux_ok = false;                        // the pad registers could be read
};

// Resolve `assign` (role -> route id or "none"). `boot`/`live` map pin id ->
// current function value where known; at_boot writes the boot-only changes too.
Plan plan(const Board& b, const std::map<std::string, std::string>& assign,
          const std::map<std::string, long>& boot,
          const std::map<std::string, long>& live, bool at_boot);

// A route the plan has accepted uses the pin the user LED shares (Orange Pi
// R1: its status LED is header pin 19, SPI1's data line): the LED then
// belongs to that route and the helper is kept off it.
bool led_pin_taken(const Board& b, const Plan& p);

// Pad registers of a mux board: live values now, and the first ones seen
// since boot (BOOT, written when absent). false when /dev/mem is unavailable.
bool read_mux(const Board& b, std::map<std::string, long>& live, std::string& err);
bool boot_mux(const Board& b, std::map<std::string, long>& boot);
bool write_mux(const Board& b, const std::vector<Step>& steps, std::string& err);

// Apply the saved (or default) assignment: pad registers, the boot snapshot
// and STATUS. The boot script and the Pins tab share this one path. `pads_set`
// tells whether the registers were really written (always so on a board with
// fixed pads); with no /dev/mem the change is only saved for the next boot.
bool apply(const Board& b, const std::map<std::string, std::string>& assign,
           bool at_boot, std::string& log, bool* pads_set = nullptr);

// The function a pin carries now ("UART1_TX"), from the live value.
std::string fn_at(const Pin& p, long v);

}  // namespace pinout
#endif
