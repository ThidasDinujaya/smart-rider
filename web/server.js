'use strict';

const http = require('http');
const fs = require('fs');
const path = require('path');
const os = require('os');

const PORT = Number(process.env.PORT) || 3000;
const DEMO = process.env.DEMO !== '0';
const DEVICE_KEY = process.env.DEVICE_KEY || '';
const DEVICE_TIMEOUT_MS = 8000;
const HISTORY_LENGTH = 120;
const MAX_EVENTS = 50;
const IMPACT_HOLD_MS = 10000;
const PUBLIC_DIR = path.join(__dirname, 'public');

// Alert thresholds. The alcohol values are raw ADC readings and must be
// calibrated for your own MQ-3 module after it has warmed up.
const LIMITS = {
  alcoholWarn: 1200,
  alcoholDanger: 2000,
  impactG: 3.0,
  drowsyWarnMs: 800,
  drowsyDangerMs: 2000,
  batteryLowV: 3.5,
  batteryCriticalV: 3.3,
};

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

const COMMANDS = ['buzzer', 'vibrate', 'led'];

let latest = null;
let lastDeviceAt = 0;
let lastImpactAt = 0;
let pendingCommand = null;
const history = [];
const events = [];
const activeAlerts = new Map();
const clients = new Set();

// ---------- helpers ----------

const num = (v, fallback = 0) => {
  const n = Number(v);
  return Number.isFinite(n) ? n : fallback;
};
const round = (v, digits = 2) => Number(v.toFixed(digits));
const clamp = (v, lo, hi) => Math.min(Math.max(v, lo), hi);
const deg = (rad) => Math.round((rad * 180) / Math.PI);

const toVec = (v) => ({ x: num(v && v.x), y: num(v && v.y), z: num(v && v.z, 1) });
const magnitude = (v) => Math.sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
const tilt = (v) => ({
  pitch: deg(Math.atan2(-v.x, Math.hypot(v.y, v.z))),
  roll: deg(Math.atan2(v.y, v.z)),
});
const batteryPercent = (volts) =>
  volts > 0 ? clamp(Math.round(((volts - 3.3) / (4.2 - 3.3)) * 100), 0, 100) : null;

// ---------- alert rules ----------

function evaluate(r) {
  const alerts = [];
  const states = {
    worn: 'ok', strap: 'ok', eyes: 'ok', alcohol: 'ok',
    head: 'ok', impact: 'ok', battery: 'ok',
  };
  const add = (key, level, id, title, text) => {
    states[key] = level;
    alerts.push({ id, level, title, text });
  };

  if (!r.worn) {
    add('worn', 'warn', 'worn', 'Helmet not worn', 'The helmet is not on the rider\u2019s head.');
    states.strap = 'idle';
    states.eyes = 'idle';
  } else {
    if (!r.strapFastened) {
      add('strap', 'warn', 'strap', 'Chin strap open', 'Fasten the chin strap before riding.');
    }
    if (r.eyeClosedMs >= LIMITS.drowsyDangerMs) {
      add('eyes', 'danger', 'drowsy', 'Drowsiness detected',
        `Eyes have been closed for ${(r.eyeClosedMs / 1000).toFixed(1)} s. Stop and rest.`);
    } else if (r.eyeClosedMs >= LIMITS.drowsyWarnMs) {
      add('eyes', 'warn', 'drowsy', 'Eyes closing',
        'The rider\u2019s eyes are closing for longer than normal.');
    }
  }

  if (r.alcohol >= LIMITS.alcoholDanger) {
    add('alcohol', 'danger', 'alcohol', 'Alcohol detected',
      'The alcohol sensor reading is high. Do not ride.');
  } else if (r.alcohol >= LIMITS.alcoholWarn) {
    add('alcohol', 'warn', 'alcohol', 'Possible alcohol',
      'The alcohol sensor reading is above the warning level.');
  }

  if (Date.now() - lastImpactAt < IMPACT_HOLD_MS) {
    add('impact', 'danger', 'impact', 'Impact detected',
      `A shock of ${r.peakG.toFixed(1)} g was recorded. Check the rider.`);
  }

  if (r.batteryV > 0) {
    if (r.batteryV <= LIMITS.batteryCriticalV) {
      add('battery', 'danger', 'battery', 'Battery critical', 'Charge the helmet now.');
    } else if (r.batteryV <= LIMITS.batteryLowV) {
      add('battery', 'warn', 'battery', 'Battery low', 'Charge the helmet soon.');
    }
  }

  const rank = { danger: 0, warn: 1 };
  alerts.sort((a, b) => rank[a.level] - rank[b.level]);
  const level = alerts.length ? alerts[0].level : 'ok';
  return { alerts, states, level };
}

function processReading(raw, live) {
  const head = toVec(raw.head);
  const chin = toVec(raw.chin);
  const gHead = magnitude(head);
  const gChin = magnitude(chin);
  const peakG = Math.max(num(raw.peakG), gHead, gChin);
  if (peakG >= LIMITS.impactG) lastImpactAt = Date.now();
  const batteryV = round(num(raw.batteryV));

  const reading = {
    t: Date.now(),
    live,
    worn: Boolean(raw.worn),
    strapFastened: Boolean(raw.strapFastened),
    eyeClosedMs: Math.max(0, Math.round(num(raw.eyeClosedMs))),
    alcohol: Math.max(0, Math.round(num(raw.alcohol))),
    head: { ...tilt(head), g: round(gHead) },
    chin: { ...tilt(chin), g: round(gChin) },
    peakG: round(peakG),
    batteryV,
    battery: batteryPercent(batteryV),
    button: Boolean(raw.button),
  };
  Object.assign(reading, evaluate(reading));
  return reading;
}

// ---------- state and broadcasting ----------

function snapshot() {
  return { reading: latest, history, events, limits: LIMITS, demo: DEMO };
}

function send(res, name, payload) {
  res.write(`event: ${name}\ndata: ${JSON.stringify(payload)}\n\n`);
}

function updateEvents(reading) {
  const now = Date.now();
  const current = new Map(reading.alerts.map((a) => [a.id, a]));
  for (const alert of reading.alerts) {
    if (!activeAlerts.has(alert.id)) {
      events.unshift({ t: now, level: alert.level, text: alert.title });
    }
  }
  for (const [id, title] of activeAlerts) {
    if (!current.has(id)) events.unshift({ t: now, level: 'ok', text: `Cleared: ${title}` });
  }
  activeAlerts.clear();
  for (const a of reading.alerts) activeAlerts.set(a.id, a.title);
  if (events.length > MAX_EVENTS) events.length = MAX_EVENTS;
}

function publish(reading) {
  latest = reading;
  history.push({ t: reading.t, alcohol: reading.alcohol, headG: reading.head.g, chinG: reading.chin.g });
  if (history.length > HISTORY_LENGTH) history.shift();
  updateEvents(reading);
  for (const res of clients) send(res, 'reading', { reading, events });
}

// ---------- demo data (used when no helmet is connected) ----------

function demoSample() {
  const now = Date.now() / 1000;
  const s = now % 80;
  const wob = (amp, period) => amp * Math.sin(now / period);
  const vec = (x, y) => ({ x, y, z: Math.sqrt(Math.max(0, 1 - x * x - y * y)) });

  let alcohol = 280 + Math.random() * 40;
  if (s >= 20 && s < 40) alcohol = s < 30 ? 300 + (s - 20) * 130 : 1600 - (s - 30) * 130;

  return {
    worn: !(s >= 64 && s < 72),
    strapFastened: !((s >= 12 && s < 18) || (s >= 64 && s < 72)),
    eyeClosedMs: s >= 44 && s < 52 ? (s - 44) * 350 : 0,
    alcohol,
    head: vec(wob(0.25, 3), wob(0.12, 5)),
    chin: vec(wob(0.1, 4), wob(0.08, 6)),
    peakG: s >= 58 && s < 59.5 ? 4.2 : 1,
    batteryV: 3.92 + 0.02 * Math.sin(now / 20),
  };
}

function deviceConnected() {
  return Date.now() - lastDeviceAt < DEVICE_TIMEOUT_MS;
}

setInterval(() => {
  if (DEMO && !deviceConnected()) {
    if (latest && latest.live) lastImpactAt = 0; // forget real impacts when falling back to demo
    publish(processReading(demoSample(), false));
  }
}, 1000);
if (DEMO) publish(processReading(demoSample(), false));

setInterval(() => {
  for (const res of clients) res.write(': ping\n\n');
}, 15000);

// ---------- request handlers ----------

function sendJson(res, status, body) {
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store',
  });
  res.end(JSON.stringify(body));
}

function readJson(req, callback) {
  const chunks = [];
  let size = 0;
  req.on('data', (chunk) => {
    size += chunk.length;
    if (size > 10000) {
      req.destroy();
      return;
    }
    chunks.push(chunk);
  });
  req.on('end', () => {
    try {
      callback(null, JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}'));
    } catch (err) {
      callback(err);
    }
  });
}

function handleStream(req, res) {
  res.writeHead(200, {
    'Content-Type': 'text/event-stream',
    'Cache-Control': 'no-cache, no-transform',
    Connection: 'keep-alive',
  });
  res.write('retry: 2000\n\n');
  clients.add(res);
  send(res, 'init', snapshot());
  req.on('close', () => clients.delete(res));
}

function handleTelemetry(req, res) {
  if (DEVICE_KEY && req.headers['x-device-key'] !== DEVICE_KEY) {
    return sendJson(res, 401, { ok: false, error: 'Wrong or missing x-device-key header.' });
  }
  readJson(req, (err, body) => {
    if (err || !body || typeof body !== 'object' || Array.isArray(body)) {
      return sendJson(res, 400, { ok: false, error: 'Send a JSON object.' });
    }
    if (latest && !latest.live) lastImpactAt = 0; // forget demo impacts when a real helmet connects
    lastDeviceAt = Date.now();
    publish(processReading(body, true));
    const command = pendingCommand;
    pendingCommand = null;
    sendJson(res, 200, { ok: true, command });
  });
}

function handleCommand(req, res) {
  readJson(req, (err, body) => {
    const action = body && body.action;
    if (err || !COMMANDS.includes(action)) {
      return sendJson(res, 400, { ok: false, message: `Use one of: ${COMMANDS.join(', ')}.` });
    }
    if (!deviceConnected()) {
      return sendJson(res, 200, {
        ok: true,
        delivered: false,
        message: 'No helmet is connected, so nothing was sent.',
      });
    }
    pendingCommand = action;
    sendJson(res, 200, { ok: true, delivered: true, message: 'Command queued for the helmet.' });
  });
}

function serveStatic(req, res) {
  let urlPath;
  try {
    urlPath = decodeURIComponent(req.url.split('?')[0]);
  } catch (err) {
    res.writeHead(400);
    return res.end('Bad request');
  }
  if (urlPath === '/') urlPath = '/index.html';
  const filePath = path.normalize(path.join(PUBLIC_DIR, urlPath));
  if (!filePath.startsWith(PUBLIC_DIR + path.sep)) {
    res.writeHead(403);
    return res.end('Forbidden');
  }
  fs.readFile(filePath, (err, data) => {
    if (err) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      return res.end('Not found');
    }
    res.writeHead(200, { 'Content-Type': MIME[path.extname(filePath)] || 'application/octet-stream' });
    res.end(req.method === 'HEAD' ? undefined : data);
  });
}

const server = http.createServer((req, res) => {
  const url = req.url.split('?')[0];
  if (req.method === 'GET' && url === '/api/stream') return handleStream(req, res);
  if (req.method === 'GET' && url === '/api/state') return sendJson(res, 200, snapshot());
  if (req.method === 'POST' && url === '/api/telemetry') return handleTelemetry(req, res);
  if (req.method === 'POST' && url === '/api/command') return handleCommand(req, res);
  if (req.method === 'GET' && url === '/api/command') {
    const command = pendingCommand;
    pendingCommand = null;
    return sendJson(res, 200, { command });
  }
  if (req.method === 'GET' || req.method === 'HEAD') return serveStatic(req, res);
  res.writeHead(405);
  res.end();
});

server.listen(PORT, '0.0.0.0', () => {
  console.log(`Helmet dashboard running on port ${PORT}`);
  console.log(`  This computer:  http://localhost:${PORT}`);
  for (const list of Object.values(os.networkInterfaces())) {
    for (const addr of list || []) {
      if (addr.family === 'IPv4' && !addr.internal) {
        console.log(`  On your network (use this in the ESP32 code): http://${addr.address}:${PORT}`);
      }
    }
  }
  console.log(DEMO ? '  Demo data is shown until a helmet connects.' : '  Demo data is off.');
});
