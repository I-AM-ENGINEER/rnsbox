// web.h — shared helpers for route handlers (auth gate, base URL, apply).
#ifndef RNSBOX_WEB_H
#define RNSBOX_WEB_H

#include "http.h"
#include <string>

namespace web {

// Base app URL = SCRIPT_NAME (where uhttpd mapped the CGI), default /cgi-bin/portal.
std::string base();

// Gate a route on a valid session. On failure, fills res (302 to login for a
// page, 401 JSON for an API route) and returns false. A page GET redirects to
// login?next=<this path+query>, so a deep link lands back where it pointed.
bool require_auth(const http::Request& req, http::Response& res, bool json);

// True if `next` is a safe post-login redirect target: a local portal path —
// exactly base() or base()+"/..." — with no backslash, no "//" anywhere and no
// control byte (< 0x20 or 0x7f). Blocks open redirects ("/\evil", "//evil",
// "http://...") and header injection through the Location value.
bool is_local_next(const std::string& next);

// Replace every occurrence of `from` with `to`.
std::string replace_all(std::string s, const std::string& from, const std::string& to);

// Run `/etc/init.d/<name> <arg>` (no shell). Returns true on exit 0.
// The two-arg form with a non-null `reason` also fetches the script's own
// diagnostic: its last "<name>: ..." output line (e.g. "not running - no
// announce sent (start it first)"), empty when the script said nothing —
// one blanket failure message for every mode lies about most of them.
bool run_init(const char* name, const char* arg, std::string* reason);
inline bool run_init(const char* name, const char* arg = "restart") {
    return run_init(name, arg, nullptr);
}

// Emit a small JSON {"ok":true} / {"ok":false,"error":"..."} result.
void json_ok(http::Response& res);
void json_err(http::Response& res, const std::string& msg, const char* status = "400 Bad Request");

}  // namespace web
#endif
