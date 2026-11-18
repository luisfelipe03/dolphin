// Phone side of the Dolphin phone remote. Protocol: Source/Core/InputCommon/ControllerInterface/
// PhoneRemote/Protocol.h. All values little-endian.
"use strict";

const BUTTONS = {
  A: 1 << 0, B: 1 << 1, One: 1 << 2, Two: 1 << 3, Minus: 1 << 4, Plus: 1 << 5, Home: 1 << 6,
  Up: 1 << 7, Down: 1 << 8, Left: 1 << 9, Right: 1 << 10, Recenter: 1 << 11,
  // Nunchuk layout.
  C: 1 << 12, Z: 1 << 13, NunchukShake: 1 << 14,
};
// Set in every input message while the Nunchuk layout is on screen: the Nunchuk is plugged in.
const NUNCHUK_ATTACHED = 1 << 15;
const MSG = { HELLO: 0x01, INPUT: 0x02, PING: 0x03, RTT: 0x04, SETTINGS: 0x05 };
const SERVER = { SLOT: 0x81, FULL: 0x82, RUMBLE: 0x83, PONG: 0x84, REPLACED: 0x85, RELEASED: 0x86,
  SPEAKER: 0x87 };

const GRAVITY = 9.80665;
// The server drops a phone that is silent for 2 s; ping often enough that a phone with no
// motion sensor (buttons only) never gets close.
const PING_INTERVAL_MS = 500;
const PONG_TIMEOUT_MS = 2000;
const SLOW_RTT_MS = 50;
const RECONNECT_MIN_MS = 250;
const RECONNECT_MAX_MS = 2000;
// After this many failed attempts without ever opening, suggest scanning the QR code again
// (the browser does not expose the 403 a stale pairing code gets).
const FAILED_OPENS_BEFORE_HINT = 4;
// A motion sample's duration travels in one byte, in units of 0.25 ms.
const DT_UNIT_MS = 0.25;
const DT_MAX_MS = 255 * DT_UNIT_MS;
const DEFAULT_SAMPLE_MS = 16;
// No motion event this long after asking for the sensors means there are none.
const MOTION_CHECK_MS = 1500;

// Speaker audio is scheduled this far ahead, to absorb the network's uneven delivery.
const SPEAKER_LEAD_S = 0.06;
// More than this already queued means the phone fell behind: drop audio instead of lagging.
const SPEAKER_MAX_QUEUED_S = 0.3;
// iPhone has no vibration for web pages: a rumble there is a buzz on the speaker plus, where
// the system allows it, the tick a switch control makes, repeated.
const HAPTIC_TICK_MS = 40;
const RUMBLE_BUZZ_HZ = 150;
const RUMBLE_BUZZ_GAIN = 0.35;

// Forward/backward travel estimate (see updateTravel). Seconds, m/s^2 and metres.
const TRAVEL_BIAS_TAU = 2;
const TRAVEL_NOISE = 0.2;
const TRAVEL_SPEED_TAU = 0.8;
const TRAVEL_TAU = 1.2;
const TRAVEL_LIMIT = 0.6;
const TRAVEL_MAX_DT = 0.1;

const $ = (id) => document.getElementById(id);

const state = {
  token: null,
  id: null,
  socket: null,
  joined: false,
  // Stopped for good (room full, replaced, released): no automatic reconnection.
  stopped: false,
  // The page is hidden: stay disconnected so the slot goes neutral instead of frozen.
  paused: false,
  buttons: 0,
  // pointerId -> mask of the button(s) under that finger.
  pointers: new Map(),
  // Nunchuk stick: -1..1, right and up positive, and the finger that is on it.
  stick: { x: 0, y: 0 },
  stickPointer: null,
  motion: { up: GRAVITY, left: 0, forward: 0, pitchUp: 0, rollLeft: 0, yawLeft: 0 },
  travel: { bias: 0, speed: 0, x: 0 },
  motionSeen: false,
  lastMotionTime: null,
  reconnectDelay: RECONNECT_MIN_MS,
  reconnectTimer: null,
  failedOpens: 0,
  nonce: 0,
  pings: new Map(),
  lastPong: 0,
  pingTimer: null,
  wakeLock: null,
  mode: null,
  settings: null,
  // Whether the game currently wants the controller to rumble.
  rumbleWanted: false,
};

// ---------- Layout mode ----------

// The layout is chosen with the on-screen button only, never by turning the phone, so a sharp
// turn in Mario Kart cannot swap it mid-game. The horizontal layout is drawn rotated inside a
// portrait page, which is why the iPhone's rotation lock should be on.
const MODE_VERTICAL = "vertical";
const MODE_HORIZONTAL = "horizontal";
const MODE_NUNCHUK = "nunchuk";
const MODES = [MODE_VERTICAL, MODE_HORIZONTAL, MODE_NUNCHUK];
const MODE_LABELS = { vertical: "Vertical", horizontal: "Horizontal", nunchuk: "Nunchuk" };
// Below this deflection (fraction of full) the stick reads as centred, so a resting thumb does
// not drift; past it the range is stretched back to the full 0..1.
const STICK_DEAD_ZONE = 0.06;

// The layout the mode button switches to next.
function nextMode(mode) {
  return MODES[(MODES.indexOf(mode) + 1) % MODES.length];
}

function loadMode() {
  try {
    const saved = localStorage.getItem("phoneRemoteMode");
    return MODES.includes(saved) ? saved : MODE_VERTICAL;
  } catch (e) {
    return MODE_VERTICAL;
  }
}

function setMode(mode) {
  state.mode = mode;
  try {
    localStorage.setItem("phoneRemoteMode", mode);
  } catch (e) {
    // Ignore.
  }
  updateLayout();
}

function updateLayout() {
  const sideways = state.mode !== MODE_VERTICAL;
  const pageIsPortrait = window.innerHeight >= window.innerWidth;
  document.body.classList.toggle("horizontal", state.mode === MODE_HORIZONTAL);
  document.body.classList.toggle("nunchuk", state.mode === MODE_NUNCHUK);
  // Rotate the sideways layouts ourselves when the page itself stays portrait.
  document.body.classList.toggle("rotated", sideways && pageIsPortrait);
  document.documentElement.style.setProperty("--page-w", `${window.innerWidth}px`);
  document.documentElement.style.setProperty("--page-h", `${window.innerHeight}px`);
  $("mode").textContent = "⇄ " + MODE_LABELS[nextMode(state.mode)];
  // If Safari rotated the page, the rotation lock is off and the layout would follow the tilt.
  $("rotation-hint").hidden = pageIsPortrait;
  releaseAllButtons();
  // The other layouts unplug the Nunchuk; tell Dolphin now rather than at the next sample.
  sendInput();
}

// ---------- Identity and pairing ----------

// The pairing code arrives in the QR code's "#t=" and is copied to "?t=", because a page saved
// to the home screen is reopened at its address and not every phone keeps the "#" part.
function parseToken(hash, search) {
  const match = /(?:^#|&)t=([0-9a-f]+)/.exec(hash) || /(?:^\?|&)t=([0-9a-f]+)/.exec(search);
  return match ? match[1] : null;
}

function readToken() {
  const token = parseToken(location.hash, location.search);
  try {
    if (token && !/(?:^\?|&)t=/.test(location.search))
      history.replaceState(null, "", `${location.pathname}?t=${token}#t=${token}`);
  } catch (e) {
    // The address stays as it is; the page works the same.
  }
  return token;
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

// `sampleMs` is how long the motion values cover. Zero for a frame that only reports a button
// change: it repeats the last motion values, which Dolphin must not count as new motion.
function buildInput(sampleMs) {
  const view = new DataView(new ArrayBuffer(34));
  const nunchuk = state.mode === MODE_NUNCHUK;
  const m = state.motion;
  view.setUint8(0, MSG.INPUT);
  view.setUint8(1, Math.max(0, Math.min(255, Math.round(sampleMs / DT_UNIT_MS))));
  view.setUint16(2, state.buttons | (nunchuk ? NUNCHUK_ATTACHED : 0), true);
  [m.up, m.left, m.forward, m.pitchUp, m.rollLeft, m.yawLeft].forEach((v, i) =>
    view.setFloat32(4 + 4 * i, Number.isFinite(v) ? v : 0, true)
  );
  // Pull sensitivity: how much hand movement counts as a full pull or push.
  view.setFloat32(28, state.travel.x * state.settings.pull / 100, true);
  view.setInt8(32, nunchuk ? Math.round(state.stick.x * 127) : 0);
  view.setInt8(33, nunchuk ? Math.round(state.stick.y * 127) : 0);
  return view.buffer;
}

function buildSettings() {
  return new Uint8Array([MSG.SETTINGS, state.settings.pointer]).buffer;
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

function sendInput(sampleMs = 0) {
  if (state.joined)
    send(buildInput(sampleMs));
}

// ---------- Screens ----------

function showOverlay(text, canRejoin = false) {
  $("overlay-text").textContent = text;
  $("overlay-action").hidden = !canRejoin;
  $("overlay").hidden = false;
}

function hideOverlay() {
  $("overlay").hidden = true;
}

function showStart(text) {
  $("pad").hidden = true;
  $("start").hidden = false;
  $("start-text").textContent = text;
  $("enter").hidden = true;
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

// ---------- Settings ----------

const VOLUME_MAX = 2;
const VOLUME_STEP = 0.1;
// Sensitivities are percentages, changed 10 at a time. 100 is the Wii's own behaviour.
const POINTER_MIN = 30;
const POINTER_MAX = 200;
// 0 turns the pull off: games that are thrown or swung (skipping stones, bowling) move the
// phone forwards and backwards too, and must not get a pull on top of the real motion.
const PULL_MIN = 0;
const PULL_MAX = 200;
const PERCENT_STEP = 10;

// Saved settings, or the defaults: real vibration starts on, the simulated one (phones with no
// vibration for web pages, i.e. iPhone) starts off.
function parseSettings(raw, canVibrate) {
  const settings = { rumble: canVibrate, volume: 1, pointer: 100, pull: 100 };
  try {
    const saved = JSON.parse(raw);
    if (saved && typeof saved.rumble === "boolean")
      settings.rumble = saved.rumble;
    if (saved && Number.isFinite(saved.volume))
      settings.volume = Math.min(Math.max(saved.volume, 0), VOLUME_MAX);
    if (saved && Number.isFinite(saved.pointer))
      settings.pointer = Math.min(Math.max(Math.round(saved.pointer), POINTER_MIN), POINTER_MAX);
    if (saved && Number.isFinite(saved.pull))
      settings.pull = Math.min(Math.max(Math.round(saved.pull), PULL_MIN), PULL_MAX);
  } catch (e) {
    // Nothing saved, or not valid: defaults.
  }
  return settings;
}

function stepVolume(volume, direction) {
  const steps = Math.round(volume / VOLUME_STEP) + direction;
  return Math.min(Math.max(Math.round(steps * VOLUME_STEP * 100) / 100, 0), VOLUME_MAX);
}

function stepPercent(value, direction, min, max) {
  const next = (Math.round(value / PERCENT_STEP) + direction) * PERCENT_STEP;
  return Math.min(Math.max(next, min), max);
}

function pullLabel(pull) {
  return pull === 0 ? "Desligado" : pull + "%";
}

function canVibrate() {
  return typeof navigator.vibrate === "function";
}

function loadSettings() {
  let raw = null;
  try {
    raw = localStorage.getItem("phoneRemoteSettings");
  } catch (e) {
    // Private mode: defaults, not remembered.
  }
  return parseSettings(raw, canVibrate());
}

function saveSettings() {
  try {
    localStorage.setItem("phoneRemoteSettings", JSON.stringify(state.settings));
  } catch (e) {
    // Private mode: the settings last until the page closes.
  }
}

function showSettings() {
  const settings = state.settings;
  $("rumble-label").textContent = canVibrate() ? "Vibração" : "Vibração simulada (zumbido)";
  $("rumble-toggle").textContent = settings.rumble ? "Ligada" : "Desligada";
  $("rumble-toggle").classList.toggle("on", settings.rumble);
  $("volume-value").textContent = Math.round(settings.volume * 100) + "%";
  $("pointer-value").textContent = settings.pointer + "%";
  $("pull-value").textContent = pullLabel(settings.pull);
}

function applySettings() {
  if (audio.master)
    audio.master.gain.value = state.settings.volume;
  // Takes effect at once, also in the middle of a rumble.
  setRumble(state.rumbleWanted);
  // The pointer sensitivity is applied by Dolphin, not here.
  if (state.joined)
    send(buildSettings());
  saveSettings();
  showSettings();
}

function setupSettings() {
  $("settings").addEventListener("click", () => {
    showSettings();
    $("settings-panel").hidden = false;
  });
  $("settings-close").addEventListener("click", () => {
    $("settings-panel").hidden = true;
  });
  $("rumble-toggle").addEventListener("click", () => {
    state.settings.rumble = !state.settings.rumble;
    applySettings();
  });
  $("volume-down").addEventListener("click", () => {
    state.settings.volume = stepVolume(state.settings.volume, -1);
    applySettings();
  });
  $("volume-up").addEventListener("click", () => {
    state.settings.volume = stepVolume(state.settings.volume, 1);
    applySettings();
  });
  const stepper = (id, key, direction, min, max) => {
    $(id).addEventListener("click", () => {
      state.settings[key] = stepPercent(state.settings[key], direction, min, max);
      applySettings();
    });
  };
  stepper("pointer-down", "pointer", -1, POINTER_MIN, POINTER_MAX);
  stepper("pointer-up", "pointer", 1, POINTER_MIN, POINTER_MAX);
  stepper("pull-down", "pull", -1, PULL_MIN, PULL_MAX);
  stepper("pull-up", "pull", 1, PULL_MIN, PULL_MAX);
}

// ---------- Sound and vibration ----------

const audio = {
  context: null,
  // Speaker chain: sources -> filter -> gain (the game's volume) -> master (the user's) -> output.
  filter: null,
  gain: null,
  master: null,
  nextTime: 0,
  rate: 0,
  resampler: { last: 0, phase: 0 },
  buzz: null,
  hapticTimer: null,
};

// Must run inside a tap: browsers only let sound start from a user gesture.
function startAudio() {
  const Context = window.AudioContext || window.webkitAudioContext;
  if (!Context)
    return;
  try {
    // Play even with the iPhone's silent switch on, like a game would.
    if (navigator.audioSession)
      navigator.audioSession.type = "playback";
  } catch (e) {
    // Older systems: the silent switch mutes the speaker sound.
  }
  if (!audio.context) {
    audio.context = new Context({ latencyHint: "interactive" });
    audio.filter = audio.context.createBiquadFilter();
    audio.filter.type = "lowpass";
    audio.gain = audio.context.createGain();
    audio.master = audio.context.createGain();
    audio.master.gain.value = state.settings.volume;
    audio.filter.connect(audio.gain);
    audio.gain.connect(audio.master);
    audio.master.connect(audio.context.destination);
  }
  audio.context.resume();
}

// Speaker message: type, volume (0-255), sample rate (u16), then s16 samples. Returns
// { rate, volume (0-1), samples (Float32Array, -1..1) } or null.
function parseSpeaker(view) {
  const count = (view.byteLength - 4) >> 1;
  const rate = view.byteLength >= 4 ? view.getUint16(2, true) : 0;
  if (count <= 0 || rate === 0)
    return null;
  const samples = new Float32Array(count);
  for (let i = 0; i < count; i++)
    samples[i] = view.getInt16(4 + 2 * i, true) / 32768;
  return { rate, volume: view.getUint8(1) / 255, samples };
}

// Converts `input` from `inRate` to `outRate` by linear interpolation. `st` carries the last
// sample and the fractional position from one chunk to the next, so consecutive chunks join
// without clicks or drift.
function resampleSpeaker(input, inRate, outRate, st) {
  const step = inRate / outRate;
  const out = [];
  let pos = st.phase;
  for (; pos < input.length; pos += step) {
    const i = Math.floor(pos);
    const before = i === 0 ? st.last : input[i - 1];
    out.push(before + (input[i] - before) * (pos - i));
  }
  st.phase = pos - input.length;
  st.last = input[input.length - 1];
  return Float32Array.from(out);
}

function playSpeaker(view) {
  const context = audio.context;
  const message = parseSpeaker(view);
  if (!context || !message || context.state !== "running")
    return;

  const now = context.currentTime;
  if (audio.nextTime - now > SPEAKER_MAX_QUEUED_S)
    return;
  // Start of a sound (or the queue ran dry): begin a little ahead, from a clean slate.
  if (audio.nextTime < now || message.rate !== audio.rate) {
    audio.nextTime = Math.max(audio.nextTime, now + SPEAKER_LEAD_S);
    audio.rate = message.rate;
    audio.resampler = { last: 0, phase: 0 };
    // Nothing above half the original rate is real signal, only interpolation noise.
    audio.filter.frequency.value = message.rate / 2;
  }

  const samples = resampleSpeaker(message.samples, message.rate, context.sampleRate,
                                  audio.resampler);
  if (samples.length === 0)
    return;
  const buffer = context.createBuffer(1, samples.length, context.sampleRate);
  buffer.getChannelData(0).set(samples);
  const source = context.createBufferSource();
  source.buffer = buffer;
  source.connect(audio.filter);
  audio.gain.gain.setValueAtTime(message.volume, audio.nextTime);
  source.start(audio.nextTime);
  audio.nextTime += samples.length / context.sampleRate;
}

// One light tick of the haptic engine, through the only door Safari leaves open: toggling a
// switch control. Does nothing where that is not supported.
function hapticTick() {
  const label = document.createElement("label");
  label.ariaHidden = "true";
  label.style.display = "none";
  const input = document.createElement("input");
  input.type = "checkbox";
  input.setAttribute("switch", "");
  label.appendChild(input);
  document.head.appendChild(label);
  label.click();
  document.head.removeChild(label);
}

// `wanted` is what the game asked for; the user's setting has the last word.
function setRumble(wanted) {
  state.rumbleWanted = wanted;
  const on = wanted && state.settings.rumble;

  if (canVibrate()) {
    navigator.vibrate(on ? 10000 : 0);
    return;
  }

  // No vibration API (iPhone): simulate it.
  document.body.classList.toggle("rumbling", on);
  if (on && !audio.hapticTimer) {
    hapticTick();
    audio.hapticTimer = setInterval(hapticTick, HAPTIC_TICK_MS);
  } else if (!on && audio.hapticTimer) {
    clearInterval(audio.hapticTimer);
    audio.hapticTimer = null;
  }

  const context = audio.context;
  if (!context)
    return;
  if (on && !audio.buzz) {
    const oscillator = context.createOscillator();
    oscillator.type = "sawtooth";
    oscillator.frequency.value = RUMBLE_BUZZ_HZ;
    const gain = context.createGain();
    gain.gain.value = RUMBLE_BUZZ_GAIN;
    oscillator.connect(gain);
    gain.connect(context.destination);
    oscillator.start();
    audio.buzz = { oscillator, gain };
  } else if (!on && audio.buzz) {
    audio.buzz.oscillator.stop();
    audio.buzz.gain.disconnect();
    audio.buzz = null;
  }
}

function stopVibration() {
  setRumble(false);
}

// ---------- Connection ----------

function connect() {
  clearTimeout(state.reconnectTimer);
  if (state.stopped || state.paused || state.socket)
    return;

  const socket = new WebSocket(`wss://${location.host}/ws?t=${state.token}`);
  socket.binaryType = "arraybuffer";
  socket.opened = false;
  state.socket = socket;

  socket.onopen = () => {
    socket.opened = true;
    state.failedOpens = 0;
    state.reconnectDelay = RECONNECT_MIN_MS;
    state.lastPong = performance.now();
    socket.send(buildHello());
  };
  socket.onmessage = (event) => handleMessage(new DataView(event.data));
  socket.onclose = () => onDisconnected(socket);
}

// The connection is gone, or as good as gone. Called from onclose, and directly when the pings
// stop being answered, because a dead Wi-Fi path can take many seconds to fire onclose.
function onDisconnected(socket) {
  if (state.socket !== socket)
    return;
  state.socket = null;
  state.joined = false;
  setRtt(null);
  setSlot(-1);
  // The game cannot tell us to stop any more.
  stopVibration();
  socket.onclose = null;
  socket.onmessage = null;
  socket.close();

  if (state.stopped || state.paused)
    return;

  if (!socket.opened)
    state.failedOpens++;
  showOverlay(
    state.failedOpens >= FAILED_OPENS_BEFORE_HINT
      ? "Não foi possível conectar. Se o Dolphin foi reiniciado, escaneie o QR code de novo."
      : "Reconectando…"
  );
  state.reconnectTimer = setTimeout(connect, state.reconnectDelay);
  state.reconnectDelay = Math.min(state.reconnectDelay * 2, RECONNECT_MAX_MS);
}

function handleMessage(view) {
  if (view.byteLength === 0)
    return;
  switch (view.getUint8(0)) {
  case SERVER.SLOT:
    state.joined = true;
    setSlot(view.getUint8(1));
    hideOverlay();
    send(buildSettings());
    sendInput();
    break;
  case SERVER.FULL:
    stop("Sala cheia: já há 4 controles conectados.", true);
    break;
  case SERVER.REPLACED:
    stop("Este controle foi aberto em outra aba.");
    break;
  case SERVER.RELEASED:
    stop("O Dolphin liberou este controle.", true);
    break;
  case SERVER.RUMBLE:
    setRumble(view.getUint8(1) !== 0);
    break;
  case SERVER.SPEAKER:
    playSpeaker(view);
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

// Stops for good: no automatic reconnection. With `canRejoin`, offers a button to try again.
function stop(text, canRejoin = false) {
  state.stopped = true;
  const socket = state.socket;
  if (socket)
    onDisconnected(socket);
  showOverlay(text, canRejoin);
}

function rejoin() {
  state.stopped = false;
  state.failedOpens = 0;
  state.reconnectDelay = RECONNECT_MIN_MS;
  showOverlay("Conectando…");
  connect();
}

function tickPing() {
  const socket = state.socket;
  if (!socket || socket.readyState !== WebSocket.OPEN)
    return;
  const now = performance.now();
  if (now - state.lastPong > PONG_TIMEOUT_MS) {
    onDisconnected(socket);
    return;
  }
  const nonce = (state.nonce = (state.nonce + 1) >>> 0);
  state.pings.set(nonce, now);
  if (state.pings.size > 10)
    state.pings.delete(state.pings.keys().next().value);
  send(buildPing(nonce));
}

// ---------- Buttons ----------

// "A" -> A; "A+B" -> A | B.
function maskOf(name) {
  return name.split("+").reduce((mask, part) => mask | BUTTONS[part], 0);
}

// The button under a point, or null between buttons.
function buttonAt(x, y) {
  const el = document.elementFromPoint(x, y);
  return el ? el.closest("[data-button]") : null;
}

function updateButtons() {
  let mask = 0;
  for (const bits of state.pointers.values())
    mask |= bits;
  if (mask === state.buttons)
    return;
  state.buttons = mask;
  document.querySelectorAll("[data-button]").forEach((el) => {
    const bits = maskOf(el.dataset.button);
    el.classList.toggle("pressed", (mask & bits) === bits);
  });
  sendInput();
}

// The largest deflection in direction `angle` (radians) inside an octagonal gate whose corners,
// at 0°, 45°, 90°…, are at 1: the shape of the real Nunchuk's gate and of Dolphin's.
function octagonRadius(angle) {
  const eighth = Math.PI / 4;
  const within = ((angle % eighth) + eighth) % eighth;
  return Math.cos(eighth / 2) / Math.cos(within - eighth / 2);
}

// Where the stick is for a thumb at (dx, dy) screen pixels from the centre of the gate, with full
// deflection `radius` pixels away. In the rotated layout the controller is drawn turned 90°
// clockwise inside a portrait page, so the player's right is down the page and the player's up
// is towards the page's right.
function stickVector(dx, dy, radius, rotated) {
  if (!(radius > 0))
    return { x: 0, y: 0 };
  const x = (rotated ? dy : dx) / radius;
  const y = (rotated ? dx : -dy) / radius;
  const length = Math.hypot(x, y);
  if (length <= STICK_DEAD_ZONE)
    return { x: 0, y: 0 };
  const angle = Math.atan2(y, x);
  const limit = octagonRadius(angle);
  const magnitude = Math.min((length - STICK_DEAD_ZONE) / (1 - STICK_DEAD_ZONE), limit);
  return { x: Math.cos(angle) * magnitude, y: Math.sin(angle) * magnitude };
}

function setStick(x, y) {
  state.stick = { x, y };
  // Send first: what the game sees matters more than the drawing.
  sendInput();
  // The knob is drawn in the layout's own (unrotated) coordinates, where right and up are the
  // player's. Setting the transform directly avoids restyling the page on every move.
  const travel = state.stickPointer ? state.stickPointer.travel : 0;
  $("knob").style.transform =
      `translate3d(calc(-50% + ${(x * travel).toFixed(1)}px), calc(-50% - ${(y * travel).toFixed(1)}px), 0)`;
}

// Starts tracking `e`'s finger on the stick. The value follows the finger's position relative to
// the centre of the gate, from the moment it lands: no need to drag before the stick responds.
function grabStick(e) {
  const gate = $("gate").getBoundingClientRect();
  const knob = $("knob").getBoundingClientRect();
  const gateSize = Math.min(gate.width, gate.height);
  const knobSize = Math.min(knob.width, knob.height);
  state.stickPointer = {
    id: e.pointerId,
    x: gate.left + gate.width / 2,
    y: gate.top + gate.height / 2,
    // Full deflection where the knob touches the gate.
    radius: Math.max((gateSize - knobSize) / 2, 1),
    travel: Math.max((gateSize - knobSize) / 2, 0),
  };
  moveStick(e);
}

function moveStick(e) {
  const held = state.stickPointer;
  const v = stickVector(e.clientX - held.x, e.clientY - held.y, held.radius,
                        document.body.classList.contains("rotated"));
  if (v.x !== state.stick.x || v.y !== state.stick.y)
    setStick(v.x, v.y);
}

function releaseStick() {
  if (state.stick.x !== 0 || state.stick.y !== 0)
    setStick(0, 0);
  state.stickPointer = null;
}

function releaseAllButtons() {
  state.pointers.clear();
  releaseStick();
  updateButtons();
}

function setupButtons() {
  const pad = $("pad");

  // Fingers are tracked on the whole pad rather than per button, so a thumb can slide from A
  // onto A+B or B without lifting, and each finger presses whatever is under it right now.
  pad.addEventListener("pointerdown", (e) => {
    // The stick takes the first finger that lands anywhere on its area, which is larger than
    // the gate drawn in it so the thumb does not have to be precise.
    const under = document.elementFromPoint(e.clientX, e.clientY);
    if (under && under.closest("#stick") && state.stickPointer === null) {
      e.preventDefault();
      grabStick(e);
      return;
    }
    const button = buttonAt(e.clientX, e.clientY);
    if (!button)
      return;
    e.preventDefault();
    state.pointers.set(e.pointerId, maskOf(button.dataset.button));
    updateButtons();
  });
  pad.addEventListener("pointermove", (e) => {
    if (state.stickPointer && state.stickPointer.id === e.pointerId) {
      moveStick(e);
      return;
    }
    if (!state.pointers.has(e.pointerId))
      return;
    // Over a gap between buttons the finger keeps what it was pressing.
    const button = buttonAt(e.clientX, e.clientY);
    if (!button)
      return;
    const bits = maskOf(button.dataset.button);
    if (bits !== state.pointers.get(e.pointerId)) {
      state.pointers.set(e.pointerId, bits);
      updateButtons();
    }
  });
  const release = (e) => {
    if (state.stickPointer && state.stickPointer.id === e.pointerId) {
      releaseStick();
      return;
    }
    if (state.pointers.delete(e.pointerId))
      updateButtons();
  };
  pad.addEventListener("pointerup", release);
  pad.addEventListener("pointercancel", release);

  document.addEventListener("contextmenu", (e) => e.preventDefault());

  // Safari ignores user-scalable=no: block double-tap zoom and pinch on the controller.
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
    setMode(nextMode(state.mode));
  });
  window.addEventListener("resize", updateLayout);
  window.addEventListener("orientationchange", updateLayout);
}

// ---------- Motion ----------

// The phone stands in for the Wii Remote itself, in both layouts: its top edge is the remote's
// front, its screen is the remote's button face. Vertical: top edge at the TV, screen up.
// Horizontal: top edge to the left, like a Wii Remote held sideways.
//
// Device axes follow the W3C spec: x right, y towards the top edge, z out of the screen.
// Safari on iOS differs from the spec (which Chrome on Android follows) in two ways:
//  - accelerationIncludingGravity has the opposite sign;
//  - rotationRate reports alpha/beta/gamma as rotation about x/y/z, instead of z/x/y.
// `twoHanded` is the Nunchuk layout: the phone is held like a gamepad, top edge to the left,
// screen facing the player and its back towards the TV. The Wii Remote it stands for still
// points at the TV, so its axes are different ones of the phone: up is the phone's right edge
// (x), left is the phone's top (y) and forward is out of the phone's back (-z).
function toWiimoteMotion(event, ios, twoHanded = false) {
  const g = event.accelerationIncludingGravity;
  const r = event.rotationRate;
  if (!g || g.x === null || !r || r.alpha === null)
    return null;

  const s = ios ? -1 : 1;
  const rad = Math.PI / 180;
  const rx = (ios ? r.alpha : r.beta) * rad;
  const ry = (ios ? r.beta : r.gamma) * rad;
  const rz = (ios ? r.gamma : r.alpha) * rad;
  if (twoHanded) {
    return {
      up: s * g.x,
      left: s * g.y,
      forward: -s * g.z,
      pitchUp: -ry,
      rollLeft: rz,
      yawLeft: rx,
    };
  }
  return {
    up: s * g.z,
    left: -s * g.x,
    forward: s * g.y,
    pitchUp: rx,
    rollLeft: -ry,
    yawLeft: rz,
  };
}

function sampleDuration(event) {
  const last = state.lastMotionTime;
  state.lastMotionTime = event.timeStamp;
  if (last === null || !(event.timeStamp > last)) {
    // Safari reports `interval` in seconds, the spec says milliseconds.
    const interval = event.interval > 0 && event.interval < 1 ? event.interval * 1000 :
                                                                 event.interval;
    return interval > 0 ? Math.min(interval, DT_MAX_MS) : DEFAULT_SAMPLE_MS;
  }
  return Math.min(event.timeStamp - last, DT_MAX_MS);
}

// Acceleration along the phone's length with gravity already removed by the system, in the
// same convention as toWiimoteMotion (positive = towards the top of the phone). Null when the
// phone does not provide it.
function linearForward(event, ios, twoHanded = false) {
  const a = event.acceleration;
  if (!a || a.y === null || a.y === undefined)
    return null;
  const s = ios ? -1 : 1;
  return twoHanded ? -s * a.z : s * a.y;
}

function newTravel() {
  return { bias: 0, speed: 0, x: 0 };
}

// Some games (pulling a pool cue back, thrusting forward) read how far the Wii Remote is from
// the screen. A phone cannot measure position, but over a short gesture the acceleration,
// integrated twice, says how far the hand went. Left alone that drifts without bound, so the
// estimate forgets: a slowly changing offset is subtracted, and speed and distance both decay
// back to zero within a second or so of the hand stopping. Returns metres, + forward.
function updateTravel(st, accel, dt) {
  if (!Number.isFinite(accel) || !(dt > 0))
    return st.x;
  dt = Math.min(dt, TRAVEL_MAX_DT);
  st.bias += (accel - st.bias) * (1 - Math.exp(-dt / TRAVEL_BIAS_TAU));
  let a = accel - st.bias;
  if (Math.abs(a) < TRAVEL_NOISE)
    a = 0;
  st.speed = (st.speed + a * dt) * Math.exp(-dt / TRAVEL_SPEED_TAU);
  st.x = (st.x + st.speed * dt) * Math.exp(-dt / TRAVEL_TAU);
  st.x = Math.max(-TRAVEL_LIMIT, Math.min(TRAVEL_LIMIT, st.x));
  return st.x;
}

function onMotion(event) {
  const twoHanded = state.mode === MODE_NUNCHUK;
  const motion = toWiimoteMotion(event, isIOS(), twoHanded);
  if (!motion)
    return;
  const sampleMs = sampleDuration(event);
  const forward = linearForward(event, isIOS(), twoHanded);
  if (forward !== null)
    updateTravel(state.travel, forward, (sampleMs || DEFAULT_SAMPLE_MS) / 1000);
  if (!state.motionSeen) {
    state.motionSeen = true;
    $("no-motion").hidden = true;
  }
  state.motion = motion;
  sendInput(sampleMs);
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

// ---------- Screen wake lock and page visibility ----------

async function keepAwake() {
  if (!("wakeLock" in navigator) || document.visibilityState !== "visible")
    return;
  try {
    state.wakeLock = await navigator.wakeLock.request("screen");
  } catch (e) {
    // Not fatal: the screen may dim during long pauses.
  }
}

function onVisibilityChange() {
  if (!state.token || $("pad").hidden)
    return;

  if (document.visibilityState !== "visible") {
    // Locked screen or another app: let go of every button and disconnect, so Dolphin sees a
    // controller at rest instead of the last motion frame frozen in place.
    state.paused = true;
    releaseAllButtons();
    state.lastMotionTime = null;
    state.travel = newTravel();
    const socket = state.socket;
    if (socket)
      onDisconnected(socket);
    return;
  }

  state.paused = false;
  keepAwake();
  if (!state.stopped) {
    showOverlay("Reconectando…");
    connect();
  }
}

// ---------- Start ----------

async function enter() {
  $("enter").disabled = true;
  // First, while still inside the tap.
  startAudio();
  const motion = await enableMotion();
  keepAwake();

  $("start").hidden = true;
  $("pad").hidden = false;
  // Without motion only the buttons work; say so for as long as the page is open. A browser
  // may offer the API with no sensor behind it, so also check that samples really arrive.
  $("no-motion").hidden = motion;
  if (motion) {
    setTimeout(() => {
      $("no-motion").hidden = state.motionSeen;
    }, MOTION_CHECK_MS);
  }
  showOverlay("Conectando…");

  connect();
  state.pingTimer = setInterval(tickPing, PING_INTERVAL_MS);
}

function main() {
  state.settings = loadSettings();
  state.token = readToken();
  if (!state.token) {
    showStart("Escaneie o QR code mostrado no Dolphin para entrar.");
    return;
  }
  state.id = loadClientId();
  setupButtons();
  setupSettings();
  setMode(loadMode());
  $("enter").addEventListener("click", enter);
  $("overlay-action").addEventListener("click", rejoin);
  document.addEventListener("visibilitychange", onVisibilityChange);
  // The system suspends the sound when the page goes to the background or a call comes in;
  // any touch brings it back.
  const resumeAudio = () => {
    if (audio.context && audio.context.state !== "running")
      audio.context.resume();
  };
  document.addEventListener("pointerdown", resumeAudio, true);
  document.addEventListener("touchend", resumeAudio, true);
}

main();
