// Phone side of the Dolphin phone remote. Protocol: Source/Core/InputCommon/ControllerInterface/
// PhoneRemote/Protocol.h. All values little-endian.
"use strict";

const BUTTONS = {
  A: 1 << 0, B: 1 << 1, One: 1 << 2, Two: 1 << 3, Minus: 1 << 4, Plus: 1 << 5, Home: 1 << 6,
  Up: 1 << 7, Down: 1 << 8, Left: 1 << 9, Right: 1 << 10, Recenter: 1 << 11,
};
const MSG = { HELLO: 0x01, INPUT: 0x02, PING: 0x03, RTT: 0x04 };
const SERVER = { SLOT: 0x81, FULL: 0x82, RUMBLE: 0x83, PONG: 0x84, REPLACED: 0x85, RELEASED: 0x86 };

const GRAVITY = 9.80665;
const PING_INTERVAL_MS = 1000;
const PONG_TIMEOUT_MS = 2000;
const SLOW_RTT_MS = 50;
const RECONNECT_MIN_MS = 250;
const RECONNECT_MAX_MS = 2000;
// After this many failed attempts without ever opening, suggest scanning the QR code again
// (the browser does not expose the 403 a stale pairing code gets).
const FAILED_OPENS_BEFORE_HINT = 4;

const $ = (id) => document.getElementById(id);

const state = {
  token: null,
  id: null,
  socket: null,
  joined: false,
  stopped: false,
  buttons: 0,
  pointers: new Map(),
  motion: { up: GRAVITY, left: 0, forward: 0, pitchUp: 0, rollLeft: 0, yawLeft: 0 },
  reconnectDelay: RECONNECT_MIN_MS,
  reconnectTimer: null,
  failedOpens: 0,
  nonce: 0,
  pings: new Map(),
  lastPong: 0,
  pingTimer: null,
  wakeLock: null,
  hold: null,
  holdCandidateSince: 0,
  mode: null,
};

// ---------- Layout mode ----------

// The layout is chosen with the on-screen button only, never by turning the phone, so a sharp
// turn in Mario Kart cannot swap it mid-game. The horizontal layout is drawn rotated inside a
// portrait page, which is why the iPhone's rotation lock should be on.
const MODE_VERTICAL = "vertical";
const MODE_HORIZONTAL = "horizontal";

function loadMode() {
  try {
    return localStorage.getItem("phoneRemoteMode") === MODE_HORIZONTAL ? MODE_HORIZONTAL :
                                                                         MODE_VERTICAL;
  } catch (e) {
    return MODE_VERTICAL;
  }
}

function setMode(mode) {
  state.mode = mode;
  state.hold = null;
  state.holdCandidateSince = 0;
  try {
    localStorage.setItem("phoneRemoteMode", mode);
  } catch (e) {
    // Ignore.
  }
  updateLayout();
}

function updateLayout() {
  const horizontal = state.mode === MODE_HORIZONTAL;
  const pageIsPortrait = window.innerHeight >= window.innerWidth;
  document.body.classList.toggle("horizontal", horizontal);
  // Rotate the horizontal layout ourselves when the page itself stays portrait.
  document.body.classList.toggle("rotated", horizontal && pageIsPortrait);
  document.documentElement.style.setProperty("--page-w", `${window.innerWidth}px`);
  document.documentElement.style.setProperty("--page-h", `${window.innerHeight}px`);
  $("mode").textContent = horizontal ? "⇄ Vertical" : "⇄ Horizontal";
  // If Safari rotated the page, the rotation lock is off and the layout would follow the tilt.
  $("rotation-hint").hidden = pageIsPortrait;
  // The layout under the fingers changed: release everything.
  state.pointers.clear();
  updateButtons();
}

// ---------- Identity and pairing ----------

function readToken() {
  const match = /(?:^#|&)t=([0-9a-f]+)/.exec(location.hash);
  return match ? match[1] : null;
}

function loadClientId() {
  let hex = null;
  try {
    hex = localStorage.getItem("phoneRemoteId");
  } catch (e) {
    // Private mode: fall back to a per-page id.
  }
  if (!hex || !/^[0-9a-f]{32}$/.test(hex)) {
    const bytes = crypto.getRandomValues(new Uint8Array(16));
    hex = Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
    try {
      localStorage.setItem("phoneRemoteId", hex);
    } catch (e) {
      // Ignore.
    }
  }
  return Uint8Array.from(hex.match(/../g), (h) => parseInt(h, 16));
}

// ---------- Messages ----------

function buildHello() {
  const out = new Uint8Array(17);
  out[0] = MSG.HELLO;
  out.set(state.id, 1);
  return out;
}

function buildInput() {
  const view = new DataView(new ArrayBuffer(28));
  const m = state.motion;
  view.setUint8(0, MSG.INPUT);
  view.setUint8(1, 0);
  view.setUint16(2, state.buttons, true);
  [m.up, m.left, m.forward, m.pitchUp, m.rollLeft, m.yawLeft].forEach((v, i) =>
    view.setFloat32(4 + 4 * i, Number.isFinite(v) ? v : 0, true)
  );
  return view.buffer;
}

function buildPing(nonce) {
  const view = new DataView(new ArrayBuffer(5));
  view.setUint8(0, MSG.PING);
  view.setUint32(1, nonce, true);
  return view.buffer;
}

function buildRtt(ms) {
  const view = new DataView(new ArrayBuffer(3));
  view.setUint8(0, MSG.RTT);
  view.setUint16(1, Math.min(ms, 0xffff), true);
  return view.buffer;
}

function send(data) {
  if (state.socket && state.socket.readyState === WebSocket.OPEN)
    state.socket.send(data);
}

function sendInput() {
  if (state.joined)
    send(buildInput());
}

// ---------- Screens ----------

function showOverlay(text) {
  $("overlay-text").textContent = text;
  $("overlay").hidden = false;
}

function hideOverlay() {
  $("overlay").hidden = true;
}

function showStart(text, warning) {
  $("pad").hidden = true;
  $("start").hidden = false;
  $("start-text").textContent = text;
  $("enter").hidden = true;
  if (warning) {
    $("start-warning").textContent = warning;
    $("start-warning").hidden = false;
  }
}

function setSlot(slot) {
  document.querySelectorAll("[data-led]").forEach((led) => {
    led.classList.toggle("on", Number(led.dataset.led) === slot);
  });
}

function setRtt(ms) {
  const el = $("rtt");
  el.textContent = ms === null ? "-- ms" : `${ms} ms`;
  el.classList.toggle("slow", ms !== null && ms > SLOW_RTT_MS);
}

// ---------- Connection ----------

function connect() {
  clearTimeout(state.reconnectTimer);
  if (state.stopped)
    return;

  const socket = new WebSocket(`wss://${location.host}/ws?t=${state.token}`);
  socket.binaryType = "arraybuffer";
  state.socket = socket;
  let opened = false;

  socket.onopen = () => {
    opened = true;
    state.failedOpens = 0;
    state.reconnectDelay = RECONNECT_MIN_MS;
    state.lastPong = performance.now();
    socket.send(buildHello());
  };

  socket.onmessage = (event) => handleMessage(new DataView(event.data));

  socket.onclose = () => {
    if (state.socket !== socket)
      return;
    state.socket = null;
    state.joined = false;
    setRtt(null);
    if (state.stopped)
      return;

    if (!opened)
      state.failedOpens++;
    showOverlay(
      state.failedOpens >= FAILED_OPENS_BEFORE_HINT
        ? "Não foi possível conectar. Se o Dolphin foi reiniciado, escaneie o QR code de novo."
        : "Reconectando…"
    );
    state.reconnectTimer = setTimeout(connect, state.reconnectDelay);
    state.reconnectDelay = Math.min(state.reconnectDelay * 2, RECONNECT_MAX_MS);
  };
}

function handleMessage(view) {
  if (view.byteLength === 0)
    return;
  switch (view.getUint8(0)) {
  case SERVER.SLOT:
    state.joined = true;
    setSlot(view.getUint8(1));
    hideOverlay();
    sendInput();
    break;
  case SERVER.FULL:
    stop("Sala cheia: já há 4 controles conectados.");
    break;
  case SERVER.REPLACED:
    stop("Este controle foi aberto em outra aba.");
    break;
  case SERVER.RELEASED:
    stop("O Dolphin liberou este controle.", true);
    break;
  case SERVER.RUMBLE:
    if (navigator.vibrate)
      navigator.vibrate(view.getUint8(1) ? 10000 : 0);
    break;
  case SERVER.PONG: {
    const nonce = view.getUint32(1, true);
    const sentAt = state.pings.get(nonce);
    state.pings.delete(nonce);
    state.lastPong = performance.now();
    if (sentAt !== undefined) {
      const ms = Math.round(state.lastPong - sentAt);
      setRtt(ms);
      send(buildRtt(ms));
    }
    break;
  }
  }
}

// Stops for good: no automatic reconnection. With `canRejoin`, offers a button to join again.
function stop(text, canRejoin = false) {
  state.stopped = true;
  state.joined = false;
  if (navigator.vibrate)
    navigator.vibrate(0);
  showOverlay(text);
  $("overlay-action").hidden = !canRejoin;
  if (state.socket)
    state.socket.close();
}

function rejoin() {
  state.stopped = false;
  state.failedOpens = 0;
  state.reconnectDelay = RECONNECT_MIN_MS;
  $("overlay-action").hidden = true;
  showOverlay("Conectando…");
  connect();
}

function tickPing() {
  if (!state.socket || state.socket.readyState !== WebSocket.OPEN)
    return;
  const now = performance.now();
  if (now - state.lastPong > PONG_TIMEOUT_MS) {
    state.socket.close();
    return;
  }
  const nonce = (state.nonce = (state.nonce + 1) >>> 0);
  state.pings.set(nonce, now);
  if (state.pings.size > 10)
    state.pings.delete(state.pings.keys().next().value);
  send(buildPing(nonce));
}

// ---------- Buttons ----------

function updateButtons() {
  let mask = 0;
  for (const bit of state.pointers.values())
    mask |= bit;
  if (mask === state.buttons)
    return;
  state.buttons = mask;
  document.querySelectorAll("[data-button]").forEach((el) => {
    el.classList.toggle("pressed", (mask & BUTTONS[el.dataset.button]) !== 0);
  });
  sendInput();
}

function setupButtons() {
  document.querySelectorAll("[data-button]").forEach((el) => {
    const bit = BUTTONS[el.dataset.button];
    el.addEventListener("pointerdown", (e) => {
      e.preventDefault();
      state.pointers.set(e.pointerId, bit);
      updateButtons();
    });
    const release = (e) => {
      if (state.pointers.get(e.pointerId) === bit) {
        state.pointers.delete(e.pointerId);
        updateButtons();
      }
    };
    el.addEventListener("pointerup", release);
    el.addEventListener("pointercancel", release);
    el.addEventListener("pointerleave", release);
  });
  document.addEventListener("contextmenu", (e) => e.preventDefault());

  // Safari ignores user-scalable=no: block double-tap zoom and pinch on the controller.
  const pad = $("pad");
  const block = (e) => {
    if (!(e.target instanceof HTMLButtonElement))
      e.preventDefault();
  };
  pad.addEventListener("touchstart", block, { passive: false });
  pad.addEventListener("touchmove", (e) => e.preventDefault(), { passive: false });
  pad.addEventListener("touchend", block, { passive: false });
  pad.addEventListener("dblclick", (e) => e.preventDefault());
  ["gesturestart", "gesturechange", "gestureend"].forEach((name) =>
    document.addEventListener(name, (e) => e.preventDefault(), { passive: false }));

  $("mode").addEventListener("click", () => {
    setMode(state.mode === MODE_HORIZONTAL ? MODE_VERTICAL : MODE_HORIZONTAL);
  });
  window.addEventListener("resize", updateLayout);
  window.addEventListener("orientationchange", updateLayout);
}

// ---------- Motion ----------

// Two ways to hold the phone as a Wii Remote:
//  FLAT:    screen up, top edge pointing at the TV (Wii Remote "forward" = phone +y).
//  UPRIGHT: screen facing the player, back pointing at the TV (Wii Remote "forward" = phone -z).
// The hold is picked from gravity and only switches while the phone is nearly still for a
// moment, so a fast swing never flips it mid-motion.
const HOLD_FLAT = "flat";
const HOLD_UPRIGHT = "upright";
const HOLD_STILL_RAD_S = 0.5;
const HOLD_SWITCH_MS = 500;

// Device axes follow the W3C spec: x right, y towards the top edge, z out of the screen.
// Safari on iOS differs from the spec (which Chrome on Android follows) in two ways:
//  - accelerationIncludingGravity has the opposite sign, hence `s`;
//  - rotationRate reports alpha/beta/gamma as rotation about x/y/z, instead of z/x/y.
function onMotion(event) {
  const g = event.accelerationIncludingGravity;
  const r = event.rotationRate;
  if (!g || g.x === null || !r || r.alpha === null) {
    sendInput();
    return;
  }

  const ios = isIOS();
  const s = ios ? -1 : 1;
  const rad = Math.PI / 180;
  const ax = s * g.x, ay = s * g.y, az = s * g.z;
  const rx = (ios ? r.alpha : r.beta) * rad;
  const ry = (ios ? r.beta : r.gamma) * rad;
  const rz = (ios ? r.gamma : r.alpha) * rad;

  // Horizontal mode: the phone is a Wii Remote held sideways (top edge to the left), so the
  // device axes are the remote's axes. The mode only changes with the on-screen button.
  if (state.mode === MODE_HORIZONTAL) {
    state.hold = HOLD_FLAT;
    state.holdCandidateSince = 0;
  } else {
    updateHold(ay, az, Math.hypot(rx, ry, rz));
  }

  const m = state.motion;
  m.left = -ax;
  m.pitchUp = rx;
  if (state.hold === HOLD_UPRIGHT) {
    m.up = ay;
    m.forward = -az;
    m.yawLeft = ry;
    m.rollLeft = rz;
  } else {
    m.up = az;
    m.forward = ay;
    m.yawLeft = rz;
    m.rollLeft = -ry;
  }
  sendInput();
}

function updateHold(ay, az, rotationSpeed) {
  const candidate = Math.abs(ay) > Math.abs(az) ? HOLD_UPRIGHT : HOLD_FLAT;
  const now = performance.now();
  if (state.hold === null || candidate === state.hold) {
    state.hold = candidate;
    state.holdCandidateSince = 0;
    return;
  }
  if (rotationSpeed > HOLD_STILL_RAD_S) {
    state.holdCandidateSince = 0;
    return;
  }
  if (!state.holdCandidateSince) {
    state.holdCandidateSince = now;
  } else if (now - state.holdCandidateSince >= HOLD_SWITCH_MS) {
    state.hold = candidate;
    state.holdCandidateSince = 0;
  }
}

function isIOS() {
  return typeof DeviceMotionEvent !== "undefined" &&
    typeof DeviceMotionEvent.requestPermission === "function";
}

async function enableMotion() {
  if (typeof DeviceMotionEvent === "undefined")
    return false;
  if (isIOS()) {
    try {
      if ((await DeviceMotionEvent.requestPermission()) !== "granted")
        return false;
    } catch (e) {
      return false;
    }
  }
  window.addEventListener("devicemotion", onMotion);
  return true;
}

// ---------- Screen wake lock ----------

async function keepAwake() {
  if (!("wakeLock" in navigator) || document.visibilityState !== "visible")
    return;
  try {
    state.wakeLock = await navigator.wakeLock.request("screen");
  } catch (e) {
    // Not fatal: the screen may dim during long pauses.
  }
}

document.addEventListener("visibilitychange", () => {
  if (document.visibilityState !== "visible" || state.stopped || !state.token)
    return;
  keepAwake();
  if (!state.socket && !$("pad").hidden)
    connect();
});

// ---------- Start ----------

async function enter() {
  $("enter").disabled = true;
  const motion = await enableMotion();
  keepAwake();

  $("start").hidden = true;
  $("pad").hidden = false;
  // Without motion only the buttons work; say so for as long as the page is open.
  $("no-motion").hidden = motion;
  showOverlay("Conectando…");

  connect();
  state.pingTimer = setInterval(tickPing, PING_INTERVAL_MS);
}

function main() {
  state.token = readToken();
  if (!state.token) {
    showStart("Escaneie o QR code mostrado no Dolphin para entrar.");
    return;
  }
  state.id = loadClientId();
  setupButtons();
  setMode(loadMode());
  $("enter").addEventListener("click", enter);
  $("overlay-action").addEventListener("click", rejoin);
}

main();
