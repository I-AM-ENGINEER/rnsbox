// simulate.h — the board simulator of the Windows build.
//
//   rnsbox.exe --board <id>    this process is that board
//   rnsbox.exe --simulate      every board at once, one process each, behind
//                              a start page; --reset boots them from defaults
//
// A simulated board serves the pages the router image serves, from the same
// handlers and pin maps; what stands in for the hardware lives under its
// root. /dev/mem is a file holding the pad registers as a plain boot leaves
// them (pinout.cpp reads and writes it exactly as it does the device),
// /dev/<bus> marks a controller the device tree has on, /boot/config.txt is
// the image's own. Booting the board here is booting it there, S30pinmux's
// run included.
#ifndef RNSBOX_WIN_SIMULATE_H
#define RNSBOX_WIN_SIMULATE_H

#ifdef _WIN32

#include <string>

#include "http.h"

namespace simulate {

// What --simulate starts: the start page on `port`, then one board per port
// after it, all on 127.0.0.1.
struct Hub {
    int port = 8040;
    bool open_browser = true;
    bool reset = false;
};

// The start page and the board processes; returns when they are stopped.
int hub(const Hub& h);

// <exe dir>\sim\<board>: the root of a board started without --root.
std::string default_root(const std::string& board);

// Before the root is seeded: knows the board (false, and `why` names the
// boards it does know), points the pin maps at the bundle, sets the board
// hook and keeps ensure_tree() from writing this PC's Reticulum config.
bool prepare(const std::string& board, const std::string& root, std::string& why);
// Firmware config, device nodes and pad registers as at a boot, then the
// saved (or default) pin assignment the way S30pinmux applies it. False
// without a pin map.
bool boot(const std::string& board);

// The simulator's notice at the top of every page it serves.
void decorate(http::Response& res);
// Its two routes: POST /sim/reboot boots the board again, POST /sim/reset
// forgets its pin assignment first. False when the path is neither.
bool route(const http::Request& req, http::Response& res);

// The dashboard's Device line for the board played (`host_device` otherwise).
std::string device_label(const std::string& host_device);

}  // namespace simulate
#endif  // _WIN32
#endif  // RNSBOX_WIN_SIMULATE_H
