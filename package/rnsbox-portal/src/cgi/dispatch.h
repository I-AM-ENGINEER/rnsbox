// dispatch.h — the shared request dispatcher.
//
// Both front ends use it: the CGI binary (uhttpd exec's it per request) and the
// native Windows server (win/main_win.cpp). It applies the request policy
// (Host allowlist, POST-only routes, same-origin check, modem port gate) and
// then calls the route handler, filling `res`. It never writes to the wire.
#ifndef RNSBOX_DISPATCH_H
#define RNSBOX_DISPATCH_H

#include "http.h"

namespace dispatch {

// Fill `res` for `req`. The caller sends it (CGI: stdout; Windows: socket).
void handle(const http::Request& req, http::Response& res);

// A route of the front end itself. `handle` offers the request to it once it
// passed the policy gates (Host allowlist, same-origin check) and before its
// own table; it answers and returns true, or returns false. The Windows board
// simulator puts its reboot and reset here; the CGI front end has none.
using Extra = bool (*)(const http::Request& req, http::Response& res);
extern Extra extra;

}  // namespace dispatch
#endif
