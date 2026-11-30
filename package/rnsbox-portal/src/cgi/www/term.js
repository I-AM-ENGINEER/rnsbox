// term.js — xterm.js bridge for the Console and NomadNet tabs.
//
// Fast path: fetch a short-lived token, open a WebSocket to the broker, and
// receive [type][payload] binary frames (1 = cell diff, 2 = full snapshot,
// 3 = raw VT, 4 = raw replay on attach).  Input goes back over the same socket
// as [1][bytes], so a keystroke no longer spawns a CGI process.  The legacy
// chunked-HTTP stream is kept as a fallback for https pages, blocked ports or
// an old broker.
(function () {
  'use strict';
  var card = document.getElementById('term-card');
  if (!card) return;
  var BASE = card.getAttribute('data-base') || '';
  var API = card.getAttribute('data-api') || '';
  var wrap = document.getElementById('term-wrap');
  var statusEl = document.getElementById('term-status');
  var dotEl = document.getElementById('term-dot');
  // NomadNet is started from its Connect button only; the Console keeps
  // connecting as soon as the page opens.
  var autostart = card.getAttribute('data-autostart') !== '0';
  var connectBtn = document.getElementById('term-connect');
  var disconnectBtn = document.getElementById('term-disconnect');
  var started = autostart;

  var darkTheme = {
    background: '#0b141a', foreground: '#d9e7f2', cursor: '#7ee787',
    cursorAccent: '#0b141a', selectionBackground: 'rgba(126,231,135,0.28)',
    black: '#1b2229', red: '#f07178', green: '#7ee787', yellow: '#e3b341',
    blue: '#6cb6ff', magenta: '#d2a8ff', cyan: '#56d4dd', white: '#d9e7f2',
    brightBlack: '#6e7f8d', brightRed: '#ff8b92', brightGreen: '#9af0a1',
    brightYellow: '#f2cc60', brightBlue: '#8cc8ff', brightMagenta: '#e2c5ff',
    brightCyan: '#76e4eb', brightWhite: '#ffffff'
  };
  var lightTheme = {
    background: '#fbfcfd', foreground: '#1f2933', cursor: '#0b6bcb',
    cursorAccent: '#fbfcfd', selectionBackground: 'rgba(11,107,203,0.20)',
    black: '#1f2933', red: '#b42318', green: '#1a7f37', yellow: '#8a6100',
    blue: '#0b6bcb', magenta: '#8250df', cyan: '#0e7490',
    // white/brightWhite are foregrounds in urwid/NomadNet; pure white on a
    // white terminal is invisible. Use readable slate tones instead.
    white: '#64748b',
    brightBlack: '#5b6770', brightRed: '#d1242f', brightGreen: '#2da44e',
    brightYellow: '#9a6700', brightBlue: '#1d4ed8', brightMagenta: '#a475f9',
    brightCyan: '#1b9aaa', brightWhite: '#1f2933'
  };

  // NomadNet/urwid paint with the 256-colour cube, not just the 16 ANSI
  // colours. xterm.js renders that cube at fixed brightness: bright yellow
  // disappears on the light theme and dark blue disappears on the dark one.
  // extendedAnsi maps indices 16..255 to theme-appropriate values.
  function xterm256(mode) {
    var cube = [0, 95, 135, 175, 215, 255];
    var out = [];
    function hx(v) {
      var s = v.toString(16);
      return s.length < 2 ? '0' + s : s;
    }
    function light(v) { return Math.round(v * 0.5); }
    function dark(r, g, b) {
      // Keep the neutral greys (panel backgrounds) dark; lift only hues that
      // are too dark to read as text on the dark terminal.
      var lo = Math.min(r, g, b), hi = Math.max(r, g, b);
      if (hi - lo < 24) return [r, g, b];
      // Colour, not grey. Scale the whole triple up so the strongest channel
      // reaches ~65% — this keeps the hue while making it visible — then
      // enforce a luminance floor: saturated blues carry almost no perceived
      // brightness (0,0,135 has L~10), so the channel-scaled colour alone is
      // still a near-invisible navy on the near-black background. Blending
      // toward white until the luminance reaches the floor keeps the hue
      // recognisable yet readable.
      var s = hi > 0 ? 166 / hi : 1;
      var out = [
        Math.min(255, Math.round(r * s)),
        Math.min(255, Math.round(g * s)),
        Math.min(255, Math.round(b * s))
      ];
      var L = 0.2126 * out[0] + 0.7152 * out[1] + 0.0722 * out[2];
      var floor = 96;
      if (L < floor) {
        var t = (floor - L) / (255 - L);
        out[0] = Math.round(out[0] + (255 - out[0]) * t);
        out[1] = Math.round(out[1] + (255 - out[1]) * t);
        out[2] = Math.round(out[2] + (255 - out[2]) * t);
      }
      return out;
    }
    for (var r = 0; r < 6; r++)
      for (var g = 0; g < 6; g++)
        for (var b = 0; b < 6; b++) {
          if (mode === 'light') {
            out.push('#' + hx(light(cube[r])) + hx(light(cube[g])) + hx(light(cube[b])));
          } else {
            var c = dark(cube[r], cube[g], cube[b]);
            out.push('#' + hx(c[0]) + hx(c[1]) + hx(c[2]));
          }
        }
    for (var i = 0; i < 24; i++) {
      var v = mode === 'light' ? light(8 + i * 10) : 8 + i * 10;
      out.push('#' + hx(v) + hx(v) + hx(v));
    }
    return out;
  }
  darkTheme.extendedAnsi = xterm256('dark');
  lightTheme.extendedAnsi = xterm256('light');

  function themeName() {
    var a = document.documentElement.getAttribute('data-theme');
    if (a === 'light' || a === 'dark') return a;
    // The terminal can be an iframe whose <html> does not carry the parent's
    // attribute; the theme toggle stores the choice in localStorage.
    try {
      var t = localStorage.getItem('rnsbox-theme');
      if (t === 'light' || t === 'dark') return t;
    } catch (e) { /* storage disabled */ }
    return 'dark';
  }
  function currentTheme() {
    return themeName() === 'light' ? lightTheme : darkTheme;
  }

  var term = new Terminal({
    cursorBlink: true,
    cursorStyle: 'block',
    scrollback: 5000,
    fontSize: 13,
    lineHeight: 1.2,
    // NomadNet/urwid draw UI ornaments from the whole Unicode BMP: rounded
    // box corners (U+256D..U+2570), ❬❭, ⧖, ∿ and emoji.  Consolas has no
    // glyphs for several of them, so keep monospace for the cell grid and let
    // the symbol/emoji faces fill in the gaps.
    fontFamily: 'ui-monospace, SFMono-Regular, Menlo, Consolas, "Cascadia Mono", ' +
                '"DejaVu Sans Mono", "Noto Sans Mono", "Segoe UI Symbol", ' +
                '"Segoe UI Emoji", "Apple Color Emoji", monospace',
    theme: currentTheme(),
    allowTransparency: false
  });
  var fit = new FitAddon.FitAddon();
  term.loadAddon(fit);
  term.open(document.getElementById('term'));

  function setStatus(text, cls) {
    statusEl.textContent = text;
    dotEl.className = 'term-dot' + (cls ? ' ' + cls : '');
  }

  function fitNow() {
    try { fit.fit(); } catch (e) { /* container not laid out yet */ }
  }

  var resizeTimer = null;
  function scheduleFit() {
    if (resizeTimer) clearTimeout(resizeTimer);
    resizeTimer = setTimeout(function () {
      resizeTimer = null;
      fitNow();
    }, 120);
  }

  // ---- shared state ----
  var lastCols = 0, lastRows = 0;
  var leaving = false, closed = false, connected = false;
  var attempts = 0;
  var reconnectTimer = null;
  var streamAbort = null, streamWatchdog = null, connectWatchdog = null;
  var encoder = new TextEncoder();

  var fast = {
    attempting: false,
    disabled: false,
    ws: null,
    open: false,
    failed: 0,
    pending: [],
    watchdog: null,
    modes: null
  };
  var fastTimer = null;

  function postResize(cols, rows) {
    // Unloading a tab can collapse the layout to 0x0; resizing the PTY to that
    // makes full-screen TUIs (NomadNet) quit. Keep the last real size instead.
    if (leaving || cols < 20 || rows < 5) return;
    if (cols === lastCols && rows === lastRows) return;
    lastCols = cols; lastRows = rows;
    if (fast.open && fast.ws) {
      try { fast.ws.send('R ' + cols + ' ' + rows); } catch (e) {}
      return;
    }
    fetch(API + '/resize?cols=' + cols + '&rows=' + rows, {
      method: 'POST', credentials: 'same-origin', cache: 'no-store'
    }).catch(function () {});
  }
  term.onResize(function (size) { postResize(size.cols, size.rows); });

  if (window.ResizeObserver) {
    new ResizeObserver(scheduleFit).observe(wrap);
  }
  window.addEventListener('resize', scheduleFit);
  wrap.addEventListener('mousedown', function () { term.focus(); });

  function applyTheme() { term.options.theme = currentTheme(); }
  new MutationObserver(applyTheme)
    .observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
  // A terminal embedded in an iframe does not get the parent's data-theme
  // changes; the toggle also writes localStorage, and the storage event is
  // delivered across same-origin documents.
  window.addEventListener('storage', function (e) {
    if (e.key === 'rnsbox-theme') applyTheme();
  });
  document.addEventListener('rnsbox-theme', applyTheme);

  // ---- input ----
  // Legacy: raw key bytes are POSTed, coalesced into ~15 ms batches.
  var pending = [];
  var inputBusy = false;
  var sendTimer = null;
  var INPUT_CHUNK = 64 * 1024;

  function takeInput() {
    var chunks = [], total = 0;
    while (pending.length && total < INPUT_CHUNK) {
      var chunk = pending[0], room = INPUT_CHUNK - total;
      if (chunk.length <= room) {
        chunks.push(chunk);
        total += chunk.length;
        pending.shift();
      } else {
        chunks.push(chunk.subarray(0, room));
        pending[0] = chunk.subarray(room);
        total = INPUT_CHUNK;
      }
    }
    var buf = new Uint8Array(total), off = 0;
    for (var i = 0; i < chunks.length; i++) { buf.set(chunks[i], off); off += chunks[i].length; }
    return buf;
  }

  function flushInput() {
    if (inputBusy || pending.length === 0) return;
    if (sendTimer) { clearTimeout(sendTimer); sendTimer = null; }
    var buf = takeInput();
    inputBusy = true;
    var ctl = new AbortController();
    var timer = setTimeout(function () {
      try { ctl.abort(); } catch (e) {}
    }, 5000);
    fetch(API + '/input', {
      method: 'POST',
      credentials: 'same-origin',
      cache: 'no-store',
      headers: { 'Content-Type': 'application/octet-stream' },
      body: buf,
      signal: ctl.signal
    }).catch(function () {}).then(function () {
      clearTimeout(timer);
      inputBusy = false;
      if (pending.length) flushInput();
    });
  }

  function fastFrame(bytes) {
    var f = new Uint8Array(bytes.length + 1);
    f[0] = 1;                 // 1 = raw input bytes
    f.set(bytes, 1);
    return f;
  }

  function sendFastOrQueue(bytes) {
    // Keep each WebSocket frame small: a large paste must not hit the broker's
    // per-frame cap, and ordering is preserved by the socket itself.
    var CHUNK = 64 * 1024;
    if (fast.open && fast.ws) {
      try {
        for (var off = 0; off < bytes.length; off += CHUNK) {
          fast.ws.send(fastFrame(bytes.subarray(off, Math.min(bytes.length, off + CHUNK))));
        }
        return;
      } catch (e) { /* fall through */ }
    }
    for (var off2 = 0; off2 < bytes.length; off2 += CHUNK) {
      fast.pending.push(fastFrame(bytes.subarray(off2, Math.min(bytes.length, off2 + CHUNK))));
    }
    while (fast.pending.length > 32) fast.pending.shift();
  }

  function sendBytes(bytes) {
    if (fast.ws || fast.attempting) {
      sendFastOrQueue(bytes);
      return;
    }
    pending.push(bytes);
    // A tiny debounce coalesces fast typing/paste into fewer CGI requests
    // while staying below the threshold of perception for a single key.
    if (inputBusy) return;
    if (sendTimer) clearTimeout(sendTimer);
    sendTimer = setTimeout(function () {
      sendTimer = null;
      flushInput();
    }, 15);
  }

  // Clipboard: xterm listens for `paste` on its helper textarea, but a
  // right-click -> Paste can land on the terminal element instead (depending
  // on the browser and focus state), which left the context menu doing
  // nothing. Catch the event at the document level and forward the text
  // ourselves; xterm's own listener is bypassed so nothing is sent twice.
  function pasteText(text) {
    if (!text) return;
    if (fast.modes && fast.modes.paste) text = '\x1b[200~' + text + '\x1b[201~';
    sendBytes(encoder.encode(text));
    term.focus();
  }
  document.addEventListener('paste', function (ev) {
    var t = ev.target;
    if (!t || !t.closest || !t.closest('#term-card')) return;
    var cd = ev.clipboardData;
    var text = cd ? cd.getData('text/plain') : '';
    if (!text) return;
    ev.preventDefault();
    ev.stopPropagation();
    pasteText(text);
  }, true);

  // The browser's context-menu Paste only goes to a focused editable element,
  // and a right-click on the terminal takes the focus off xterm's helper
  // textarea: the menu's Paste then has no target and does nothing (page is
  // plain http, so navigator.clipboard is not available either). So on every
  // right-click in the terminal the focus moves to an invisible catcher
  // under the pointer; the menu's Paste lands on it and is sent as typed
  // text. The terminal takes the focus back as soon as the menu is gone.
  var catcher = document.createElement('textarea');
  catcher.setAttribute('aria-label', 'Paste into the terminal');
  catcher.id = 'term-paste-catcher';
  catcher.autocomplete = 'off';
  catcher.style.cssText = 'position:fixed;width:1px;height:1px;opacity:0;border:0;padding:0;' +
                          'margin:0;resize:none;overflow:hidden;z-index:-1;pointer-events:none';
  wrap.appendChild(catcher);
  wrap.addEventListener('contextmenu', function (ev) {
    catcher.style.left = ev.clientX + 'px';
    catcher.style.top = ev.clientY + 'px';
    catcher.value = '';
    catcher.focus();
  });
  catcher.addEventListener('paste', function (ev) {
    var cd = ev.clipboardData;
    var text = cd ? cd.getData('text/plain') : '';
    ev.preventDefault();
    ev.stopPropagation();
    pasteText(text);
  });
  // Nothing pasted (the menu was closed, or something was typed instead):
  // hand the keyboard back to the terminal.
  catcher.addEventListener('input', function () {
    var text = catcher.value;
    catcher.value = '';
    pasteText(text);
  });
  catcher.addEventListener('keydown', function (ev) {
    // Any key is meant for the shell: hand it to the terminal. (Escape only
    // closing the menu never reaches the page, so it is a real key here.)
    ev.preventDefault();
    term.focus();
    if (ev.key.length === 1 && !ev.ctrlKey && !ev.metaKey && !ev.altKey) term.input(ev.key, true);
    else if (term.textarea) term.textarea.dispatchEvent(new KeyboardEvent('keydown', ev));
  });

  // Keep the browser's paste shortcuts working on every OS. xterm turns
  // Ctrl+V into ^V (a terminal key), so the conventional terminal paste is
  // Ctrl+Shift+V / Shift+Insert; stop those before xterm sees them and let
  // the browser's default paste action (which fires the handler above) run.
  document.addEventListener('keydown', function (ev) {
    var t = ev.target;
    if (!t || !t.closest || !t.closest('#term-card')) return;
    if ((ev.ctrlKey && ev.shiftKey && (ev.key === 'V' || ev.key === 'v')) ||
        (ev.shiftKey && ev.key === 'Insert')) {
      ev.stopPropagation();
    }
  }, true);

  term.onData(function (data) { sendBytes(encoder.encode(data)); });
  term.onBinary(function (data) {
    var out = new Uint8Array(data.length);
    for (var i = 0; i < data.length; i++) out[i] = data.charCodeAt(i) & 0xff;
    sendBytes(out);
  });

  function flushFastPending() {
    if (!fast.open || !fast.ws) return;
    var q = fast.pending;
    fast.pending = [];
    for (var i = 0; i < q.length; i++) {
      try { fast.ws.send(q[i]); } catch (e) {
        fast.pending = q.slice(i);
        return;
      }
    }
  }

  function drainFastToLegacy() {
    if (!fast.pending.length) return;
    var q = fast.pending;
    fast.pending = [];
    for (var i = 0; i < q.length; i++) pending.push(q[i].subarray(1));
    flushInput();
  }

  function touchFastWatchdog() {
    if (fast.watchdog) clearTimeout(fast.watchdog);
    fast.watchdog = setTimeout(function () {
      fast.watchdog = null;
      if (fast.ws) { try { fast.ws.close(); } catch (e) {} }
    }, 25000);
  }

  function clearFastWatchdog() {
    if (fast.watchdog) { clearTimeout(fast.watchdog); fast.watchdog = null; }
  }

  function handleFastText(s) {
    if (s === 'H') return;            // heartbeat, already touched
    if (s.charAt(0) !== '{') return;
    try {
      var o = JSON.parse(s);
      if (o && o.t === 'm') fast.modes = o;
    } catch (e) {}
  }

  function scheduleFastReconnect() {
    if (!started || closed || fastTimer) return;
    var delay = Math.min(500 * Math.pow(2, fast.failed), 5000);
    setStatus('reconnecting in ' + Math.round(delay / 1000) + 's…', 'warn');
    fastTimer = setTimeout(function () {
      fastTimer = null;
      connect();
    }, delay);
  }

  // ---- fast path: WebSocket ----
  function connectFast() {
    if (!started || closed || fast.disabled) return false;
    if (!window.WebSocket || location.protocol !== 'http:') return false;
    fast.attempting = true;
    setStatus('connecting…', '');
    fetch(API + '/ws-token', { credentials: 'same-origin', cache: 'no-store' })
      .then(function (r) {
        if (!r.ok) throw new Error('fast path unavailable');
        return r.json();
      })
      .then(function (info) {
        if (closed) return null;
        if (!info || !info.port || !info.token) throw new Error('fast path unavailable');
        var url = 'ws://' + location.hostname + ':' + info.port +
          '/term?session=' + encodeURIComponent(info.session) +
          '&token=' + encodeURIComponent(info.token) +
          '&cols=' + (term.cols || 80) + '&rows=' + (term.rows || 24);
        var ws;
        try { ws = new WebSocket(url); } catch (e) {
          throw new Error('ws failed');
        }
        ws.binaryType = 'arraybuffer';
        fast.ws = ws;
        fast.open = false;
        var opened = false;

        ws.onopen = function () {
          opened = true;
          fast.open = true;
          fast.attempting = false;
          fast.failed = 0;
          connected = true;
          attempts = 0;
          setStatus('connected', 'ok');
          try { ws.send('R ' + (term.cols || 80) + ' ' + (term.rows || 24)); } catch (e) {}
          flushFastPending();
          touchFastWatchdog();
        };

        ws.onmessage = function (ev) {
          touchFastWatchdog();
          if (typeof ev.data === 'string') { handleFastText(ev.data); return; }
          var u = new Uint8Array(ev.data);
          if (!u.length) return;
          if (u[0] === 2 || u[0] === 4) {
            // 2 = screen snapshot, 4 = raw replay after a (re)attach: both are
            // a fresh terminal state, so reset before painting.
            term.reset();
            term.write(u.subarray(1));
          } else {
            term.write(u.subarray(1));
          }
        };

        ws.onerror = function () { /* onclose follows */ };

        ws.onclose = function () {
          fast.open = false;
          fast.ws = null;
          fast.attempting = false;
          clearFastWatchdog();
          connected = false;
          if (closed) return;
          if (!opened) {
            fast.failed++;
            if (fast.failed >= 2) {
              fast.disabled = true;
              drainFastToLegacy();
              connectLegacy();
              return;
            }
          }
          scheduleFastReconnect();
        };
        return null;
      })
      .catch(function () {
        fast.attempting = false;
        fast.failed++;
        if (fast.failed >= 2) {
          fast.disabled = true;
          drainFastToLegacy();
          connectLegacy();
        } else {
          scheduleFastReconnect();
        }
      });
    return true;
  }

  // ---- legacy path: chunked HTTP ----
  function clearWatchdogs() {
    if (streamWatchdog) { clearTimeout(streamWatchdog); streamWatchdog = null; }
    if (connectWatchdog) { clearTimeout(connectWatchdog); connectWatchdog = null; }
  }

  function scheduleReconnect() {
    if (!started || closed || reconnectTimer) return;
    var delay = Math.min(500 * Math.pow(2, attempts), 5000);
    attempts++;
    setStatus('reconnecting in ' + Math.round(delay / 1000) + 's…', 'warn');
    reconnectTimer = setTimeout(function () {
      reconnectTimer = null;
      connectLegacy();
    }, delay);
  }

  function streamFailed() {
    connected = false;
    clearWatchdogs();
    if (streamAbort) { try { streamAbort.abort(); } catch (e) {} }
    if (!started || closed) return;
    scheduleReconnect();
  }

  function connectLegacy() {
    if (!started || closed) return;
    clearWatchdogs();
    if (reconnectTimer) { clearTimeout(reconnectTimer); reconnectTimer = null; }
    if (streamAbort) {
      try { streamAbort.abort(); } catch (e) {}
    }
    var ctl = new AbortController();
    streamAbort = ctl;
    setStatus('connecting…', '');
    connectWatchdog = setTimeout(function () {
      connectWatchdog = null;
      streamFailed();
    }, 10000);
    var cols = term.cols || 80, rows = term.rows || 24;

    fetch(API + '/stream?cols=' + cols + '&rows=' + rows, {
      cache: 'no-store',
      credentials: 'same-origin',
      signal: ctl.signal
    }).then(function (r) {
      if (ctl.signal.aborted) return null;
      if (connectWatchdog) { clearTimeout(connectWatchdog); connectWatchdog = null; }
      if (r.redirected) { window.location.href = r.url; return null; }
      if (r.status !== 200) {
        return r.text().then(function (t) {
          throw new Error(t || ('HTTP ' + r.status));
        });
      }
      var ct = r.headers.get('content-type') || '';
      if (ct.indexOf('application/octet-stream') < 0) {
        window.location.href = BASE + '/login';
        return null;
      }
      if (!r.body || !r.body.getReader) {
        throw new Error('This browser cannot stream the terminal');
      }
      connected = true;
      attempts = 0;
      setStatus('connected (fallback)', 'ok');
      term.reset();
      var reader = r.body.getReader();
      function pump() {
        reader.read().then(function (step) {
          if (ctl.signal.aborted) return;
          if (step.done) { streamFailed(); return; }
          term.write(step.value);
          if (streamWatchdog) clearTimeout(streamWatchdog);
          streamWatchdog = setTimeout(function () {
            streamWatchdog = null;
            streamFailed();
          }, 25000);
          pump();
        }).catch(function () {
          if (!ctl.signal.aborted) streamFailed();
        });
      }
      pump();
      return null;
    }).catch(function (err) {
      if (ctl.signal.aborted || closed) return;
      clearWatchdogs();
      connected = false;
      setStatus(err && err.message ? String(err.message) : 'console unavailable', 'err');
      scheduleReconnect();
    });
  }

  function connect() {
    if (!started || closed) return;
    clearWatchdogs();
    clearFastWatchdog();
    if (fastTimer) { clearTimeout(fastTimer); fastTimer = null; }
    if (!fast.disabled && window.WebSocket && location.protocol === 'http:') {
      if (connectFast()) return;
    }
    connectLegacy();
  }

  // Wheel fallback for full-screen apps that do not enable mouse reporting:
  // their alternate screen has no scrollback for xterm to move, so send arrow
  // keys (the classic "alternate scroll" behaviour).  When the app does ask
  // for mouse events (1000/1002/1003), xterm.js encodes the wheel itself.
  wrap.addEventListener('wheel', function (ev) {
    if (!fast.open || !fast.modes) return;
    if (!fast.modes.alt || fast.modes.mouse) return;
    if (!ev.deltaY) return;
    ev.preventDefault();
    var seq = fast.modes.app ? (ev.deltaY < 0 ? '\x1bOA' : '\x1bOB')
                             : (ev.deltaY < 0 ? '\x1b[A' : '\x1b[B');
    var n = Math.max(1, Math.min(5, Math.round(Math.abs(ev.deltaY) / 40) || 1));
    var s = '';
    for (var i = 0; i < n; i++) s += seq;
    sendBytes(encoder.encode(s));
  }, { passive: false });

  function startConnect() {
    started = true;
    attempts = 0;
    fast.failed = 0;
    fast.disabled = false;
    if (fastTimer) { clearTimeout(fastTimer); fastTimer = null; }
    if (fast.ws) {
      try { fast.ws.onclose = null; fast.ws.close(); } catch (e) {}
      fast.ws = null;
      fast.open = false;
    }
    if (streamAbort) { try { streamAbort.abort(); } catch (e) {} }
    connect();
    term.focus();
    if (connectBtn) connectBtn.style.display = 'none';
    if (disconnectBtn && !autostart) disconnectBtn.style.display = '';
  }
  document.getElementById('term-reconnect').addEventListener('click', startConnect);
  if (connectBtn) {
    connectBtn.addEventListener('click', startConnect);
    if (!autostart) {
      connectBtn.style.display = '';
      if (disconnectBtn) disconnectBtn.style.display = 'none';
      var rcBtn = document.getElementById('term-reconnect');
      var clBtn = document.getElementById('term-clear');
      if (rcBtn) rcBtn.style.display = 'none';
      if (clBtn) clBtn.style.display = 'none';
      setStatus('disconnected — press Connect', 'warn');
    }
  }

  // Detach from the session without reloading the page. The broker freezes
  // the NomadNet TUI after 30 s with no client, so this also stops the CPU
  // load. A later Connect re-attaches to the same session.
  function disconnect() {
    started = false;
    connected = false;
    fast.attempting = false;
    if (fastTimer) { clearTimeout(fastTimer); fastTimer = null; }
    if (fast.ws) {
      try { fast.ws.onclose = null; fast.ws.close(); } catch (e) {}
      fast.ws = null;
      fast.open = false;
    }
    if (streamAbort) { try { streamAbort.abort(); } catch (e) {} }
    clearWatchdogs();
    clearFastWatchdog();
    setStatus('disconnected — press Connect', 'warn');
    dotEl.className = 'term-dot';
    if (connectBtn) connectBtn.style.display = '';
    if (disconnectBtn) disconnectBtn.style.display = 'none';
  }
  if (disconnectBtn) disconnectBtn.addEventListener('click', disconnect);
  document.getElementById('term-clear').addEventListener('click', function () {
    term.clear();
    term.focus();
  });

  function leave() {
    leaving = true;
    closed = true;
    clearWatchdogs();
    clearFastWatchdog();
    if (sendTimer) { clearTimeout(sendTimer); sendTimer = null; }
    if (fastTimer) { clearTimeout(fastTimer); fastTimer = null; }
    if (fast.ws) { try { fast.ws.close(); } catch (e) {} fast.ws = null; fast.open = false; }
    if (streamAbort) { try { streamAbort.abort(); } catch (e) {} }
  }
  window.addEventListener('beforeunload', leave);
  window.addEventListener('pagehide', leave);

  document.addEventListener('visibilitychange', function () {
    if (!document.hidden && started && !connected && !closed && !reconnectTimer && !fastTimer) connect();
  });

  requestAnimationFrame(function () {
    fitNow();
    term.focus();
    if (autostart) connect();
  });
})();
