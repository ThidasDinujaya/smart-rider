(() => {
  'use strict';

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => [...root.querySelectorAll(selector)];

  // Change to -1 if the helmet tilts the wrong way on screen.
  const TILT_SIGN = 1;
  const MAX_TILT_DEG = 35;
  const STALE_MS = 5000;

  let limits = { alcoholWarn: 1200, alcoholDanger: 2000, impactG: 3 };
  let history = [];
  let events = [];
  let lastMessageAt = 0;

  // ---------- connection ----------

  function setConnection(state, text) {
    const el = $('#conn');
    el.dataset.state = state;
    el.textContent = text;
  }

  function connect() {
    const source = new EventSource('/api/stream');

    source.addEventListener('init', (e) => {
      const data = JSON.parse(e.data);
      limits = data.limits || limits;
      history = data.history || [];
      events = data.events || [];
      lastMessageAt = Date.now();
      renderEvents();
      if (data.reading) render(data.reading);
      else setConnection('wait', 'Connected, waiting for the helmet');
      drawTrends();
    });

    source.addEventListener('reading', (e) => {
      const data = JSON.parse(e.data);
      lastMessageAt = Date.now();
      events = data.events || events;
      history.push({
        t: data.reading.t,
        alcohol: data.reading.alcohol,
        headG: data.reading.head.g,
        chinG: data.reading.chin.g,
      });
      if (history.length > 120) history.shift();
      render(data.reading);
      renderEvents();
      drawTrends();
    });

    source.onerror = () => setConnection('offline', 'Server unreachable, retrying');
  }

  setInterval(() => {
    if (lastMessageAt && Date.now() - lastMessageAt > STALE_MS) {
      const seconds = Math.round((Date.now() - lastMessageAt) / 1000);
      setConnection('stale', `No data for ${seconds} s`);
    }
  }, 1000);

  // ---------- rendering ----------

  function setRow(key, state, value, sub) {
    const row = $(`.row[data-key="${key}"]`);
    row.dataset.state = state;
    $('.val', row).textContent = value;
    $('.sub', row).textContent = sub;
    const dot = $(`.sdot[data-key="${key}"]`);
    if (dot) dot.dataset.state = state;
  }

  function render(r) {
    setConnection(r.live ? 'live' : 'demo', r.live ? 'Live from the helmet' : 'Demo data, no helmet connected');

    const verdict = $('#verdict');
    verdict.dataset.level = r.level;
    const top = r.alerts[0];
    if (top) {
      const others = r.alerts.slice(1).map((a) => a.title);
      $('#verdict-main').textContent = top.title;
      $('#verdict-sub').textContent = others.length ? `${top.text} Also: ${others.join(', ')}.` : top.text;
    } else {
      $('#verdict-main').textContent = 'Ready to ride';
      $('#verdict-sub').textContent = 'Helmet on, strap fastened, no alcohol or drowsiness detected.';
    }

    const s = r.states;
    setRow('worn', s.worn, r.worn ? 'On' : 'Off', r.worn ? 'On the head' : 'Not on the head');
    setRow('strap', s.strap, r.worn ? (r.strapFastened ? 'Closed' : 'Open') : '\u2013',
      r.worn ? (r.strapFastened ? 'Fastened' : 'Not fastened') : 'Not checked');
    setRow('eyes', s.eyes, r.worn ? (r.eyeClosedMs < 500 ? 'Open' : `${(r.eyeClosedMs / 1000).toFixed(1)} s`) : '\u2013',
      r.worn ? (r.eyeClosedMs < 500 ? 'Eyes open' : 'Eyes closed for') : 'Not checked');
    setRow('alcohol', s.alcohol, String(r.alcohol),
      r.alcohol >= limits.alcoholDanger ? 'High reading' : r.alcohol >= limits.alcoholWarn ? 'Above warning level' : 'Clear');
    setRow('head', s.head, `${Math.round(Math.hypot(r.head.pitch, r.head.roll))}\u00b0`,
      `Pitch ${r.head.pitch}\u00b0, roll ${r.head.roll}\u00b0`);
    setRow('impact', s.impact, `${r.peakG.toFixed(1)} g`,
      s.impact === 'danger' ? 'Impact detected' : 'No impact');
    setRow('battery', s.battery, r.battery === null ? '\u2013' : `${r.battery}%`,
      r.batteryV > 0 ? `${r.batteryV.toFixed(2)} V` : 'No reading');

    const angle = Math.max(-MAX_TILT_DEG, Math.min(MAX_TILT_DEG, TILT_SIGN * r.head.pitch));
    $('#tilt').style.transform = `rotate(${angle}deg)`;
  }

  function formatTime(ms) {
    return new Date(ms).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
  }

  function renderEvents() {
    const list = $('#log');
    if (!events.length) {
      list.innerHTML = '<li class="empty">No alerts yet.</li>';
      return;
    }
    list.innerHTML = events
      .map((ev) => `<li class="${ev.level}"><span class="mark"></span><time>${formatTime(ev.t)}</time><span>${escapeHtml(ev.text)}</span></li>`)
      .join('');
  }

  function escapeHtml(text) {
    return String(text).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }

  // ---------- trends ----------

  function spark(el, values, { min = 0, max = 1, guides = [] }) {
    const W = 300;
    const H = 70;
    const pad = 5;
    if (values.length < 2) {
      el.innerHTML = '';
      return;
    }
    const x = (i) => (i / (values.length - 1)) * W;
    const y = (v) => H - pad - ((Math.min(Math.max(v, min), max) - min) / (max - min || 1)) * (H - 2 * pad);
    const points = values.map((v, i) => `${x(i).toFixed(1)},${y(v).toFixed(1)}`).join(' ');
    const lines = guides
      .map((g) => `<line class="guide ${g.cls}" x1="0" x2="${W}" y1="${y(g.value).toFixed(1)}" y2="${y(g.value).toFixed(1)}"/>`)
      .join('');
    el.innerHTML = `${lines}<polyline class="line" points="${points}"/>`;
  }

  function drawTrends() {
    const alcohol = history.map((h) => h.alcohol);
    const motion = history.map((h) => h.headG);
    spark($('#spark-alcohol'), alcohol, {
      min: 0,
      max: Math.max(limits.alcoholDanger * 1.3, ...alcohol),
      guides: [
        { value: limits.alcoholWarn, cls: 'warn' },
        { value: limits.alcoholDanger, cls: 'danger' },
      ],
    });
    spark($('#spark-motion'), motion, {
      min: 0,
      max: Math.max(limits.impactG * 1.3, ...motion),
      guides: [
        { value: 1, cls: 'rest' },
        { value: limits.impactG, cls: 'danger' },
      ],
    });
  }

  // ---------- interactions ----------

  $$('.row').forEach((row) => {
    const dot = () => $(`.sdot[data-key="${row.dataset.key}"]`);
    row.addEventListener('mouseenter', () => dot().classList.add('focus'));
    row.addEventListener('mouseleave', () => dot().classList.remove('focus'));
  });

  let toastTimer;
  function toast(message) {
    const el = $('#toast');
    el.textContent = message;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.textContent = ''; }, 5000);
  }

  $$('.tests button').forEach((button) => {
    button.addEventListener('click', async () => {
      try {
        const res = await fetch('/api/command', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ action: button.dataset.action }),
        });
        const data = await res.json();
        toast(data.message || 'Done.');
      } catch (err) {
        toast('Could not reach the server. Check that it is running.');
      }
    });
  });

  connect();
})();
