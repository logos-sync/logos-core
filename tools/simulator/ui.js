// LOGOS simulator UI. Included with emcc --pre-js: runs before the
// WebAssembly module is ready and starts the UI in onRuntimeInitialized.
//
// All LOGOS logic runs in the compiled library (src/logos via sim_api.cpp).
// This file only draws, converts units and models the motor (application
// side, like the real firmware would).

var LOGOS_UI = (function () {
  'use strict';

  // ---- field indices of sim_get() (keep in sync with sim_api.cpp) ----------
  var F = { removed: 0, whoami: 1, slot: 2, state: 3, base: 4, target: 5, rate: 6, corr: 7,
    phaseErr: 8, phase: 9, epoch: 10, peers: 11, ramping: 12, ppm: 13, isolated: 14,
    radioOff: 15, tx: 16, rx: 17, direct: 18, round: 19, drift: 20 };
  var STATES = ['Joining', 'Synced', 'Alone', 'Isolated'];
  var STATE_VAR = ['--joining', '--synced', '--alone', '--isolated'];

  // ---- library config fields (index = sim_cfg_* key) -------------------------
  // value shown = raw / scale
  var CFG = [
    { k: 0, label: 'Common base rate', unit: 'Hz', scale: 1, step: 0.01 },
    { k: 1, label: 'Spread (total width)', unit: 'Hz', scale: 1, step: 0.01 },
    { k: 2, label: 'Slots', unit: '', scale: 1, step: 1 },
    { k: 3, label: 'Send period', unit: 's', scale: 1e6, step: 0.1 },
    { k: 4, label: 'Send jitter ±', unit: 's', scale: 1e6, step: 0.05 },
    { k: 7, label: 'Ramp length', unit: 's', scale: 1e6, step: 0.1 },
    { k: 5, label: 'Offline timeout', unit: 's', scale: 1e6, step: 0.5 },
    { k: 6, label: 'Join window', unit: 's', scale: 1e6, step: 0.5 },
    { k: 8, label: 'Phase-lock round', unit: 's', scale: 1e6, step: 1 },
    { k: 11, label: 'Drift learning gain', unit: '', scale: 1, step: 0.1 },
    { k: 12, label: 'Max clock drift', unit: 'ppm', scale: 1, step: 10 },
    { k: 9, label: 'Max phase correction', unit: '%', scale: 0.01, step: 0.5 },
    { k: 10, label: 'Jump threshold', unit: 'cycles', scale: 1, step: 0.5 }
  ];
  function cfgField(k) { return CFG.filter(function (f) { return f.k === k; })[0]; }

  var app = { cpr: 50, cpb: 25, accel: 0 };          // application conversions
  var chan = { loss: 0, noise: 0, drift: 0 };          // channel model
  var APP = [
    { key: 'cpr', label: 'Cycles per motor revolution', unit: 'cyc', step: 0.01 },
    { key: 'cpb', label: 'Cycles per MIDI beat', unit: 'cyc', step: 0.01 },
    { key: 'accel', label: 'Motor max acceleration', unit: 'rev/s²', step: 1 }
  ];
  var CHAN = [
    { key: 'loss', label: 'Packet loss', unit: '%', step: 1 },
    { key: 'noise', label: 'Rx timestamp noise ±', unit: 'µs', step: 50 },
    { key: 'drift', label: 'Clock drift ± (new nodes)', unit: 'ppm', step: 10 }
  ];

  var M;                    // Module
  var running = true;
  var speed = 1;
  var views = [];           // per node index
  var lastFrame = 0;
  var lastSimT = 0;
  var samples = [];         // {t, rate:[], off:[]}
  var PLOT_WINDOW_S = 60;
  var logLines = [];

  function $(id) { return document.getElementById(id); }
  function css(name) { return getComputedStyle(document.documentElement).getPropertyValue(name).trim(); }
  function nodeColor(i) { return 'hsl(' + ((i * 137.508 + 200) % 360).toFixed(0) + ', 65%, 50%)'; }
  function hex4(n) { return ('0000' + n.toString(16).toUpperCase()).slice(-4); }
  function fmt(v, d) { return (isFinite(v) ? v : 0).toFixed(d); }
  function get(i, f) { return M._sim_get(i, f); }

  // ---- parameter panel ---------------------------------------------------------
  function makeRow(parent, label, unit, step, value, onInput) {
    var row = document.createElement('div');
    row.className = 'row';
    var l = document.createElement('label');
    l.textContent = label;
    var inp = document.createElement('input');
    inp.type = 'number';
    inp.step = step;
    inp.value = value;
    inp.addEventListener('input', function () { onInput(inp, row); });
    var u = document.createElement('span');
    u.className = 'unit';
    u.textContent = unit;
    row.appendChild(l); row.appendChild(inp); row.appendChild(u);
    parent.appendChild(row);
    return inp;
  }

  // config values are float32 in the library: show 6 significant digits
  function round(v) { return parseFloat(Number(v).toPrecision(6)); }

  function buildPanels() {
    var cfgBox = $('cfgFields');
    CFG.forEach(function (f) {
      f.input = makeRow(cfgBox, f.label, f.unit, f.step, round(M._sim_cfg_get(f.k) / f.scale), function (inp, row) {
        row.classList.toggle('changed', round(inp.value * f.scale) !== round(M._sim_cfg_get(f.k)));
        $('preset').value = 'custom';
        markPending();
      });
    });
    APP.forEach(function (f) {
      f.input = makeRow($('appFields'), f.label, f.unit, f.step, app[f.key], function (inp) {
        var v = parseFloat(inp.value);
        if (isFinite(v) && (f.key === 'accel' ? v >= 0 : v > 0)) app[f.key] = v;
      });
    });
    CHAN.forEach(function (f) {
      f.input = makeRow($('chanFields'), f.label, f.unit, f.step, chan[f.key], function (inp) {
        var v = parseFloat(inp.value);
        if (isFinite(v) && v >= 0) { chan[f.key] = v; pushChannel(); }
      });
    });
  }

  function markPending() {
    var any = CFG.some(function (f) { return round(f.input.value * f.scale) !== round(M._sim_cfg_get(f.k)); });
    $('btnApply').classList.toggle('warn', any);
    $('btnApply').classList.toggle('primary', !any);
  }

  function pushChannel() { M._sim_set_channel(chan.loss, chan.noise, chan.drift); }

  function applyConfig() {
    CFG.forEach(function (f) {
      var v = parseFloat(f.input.value);
      if (isFinite(v)) M._sim_cfg_set(f.k, v * f.scale);
    });
    M._sim_restart();
    CFG.forEach(function (f) {
      f.input.value = round(M._sim_cfg_get(f.k) / f.scale);
      f.input.parentNode.classList.remove('changed');
    });
    markPending();
    resetViews();
  }

  function setPreset(name) {
    CFG.forEach(function (f) { f.input.value = round(M._sim_cfg_default(f.k) / f.scale); });
    var base = name === 'default' ? M._sim_cfg_default(0) : parseFloat(name);
    if (name !== 'default') {
      cfgField(0).input.value = base;
      cfgField(1).input.value = round(base * 0.2);
      cfgField(10).input.value = round(base * 0.1);
    }
    app.cpr = round(base);             // 60 rpm at the base rate
    app.cpb = round(base / 2);         // 120 bpm at the base rate
    APP[0].input.value = app.cpr;
    APP[1].input.value = app.cpb;
    applyConfig();
  }

  // ---- nodes ---------------------------------------------------------------------
  function addNode(whoami) {
    if (M._sim_count() >= 64) return;
    var i = M._sim_add(whoami || 0);
    createView(i);
  }

  function createView(i) {
    var v = { i: i, color: nodeColor(i), motor: null, lastTx: 0, flash: 0, lagDeg: 0, offset: 0 };
    var card = document.createElement('div');
    card.className = 'card';
    card.style.setProperty('--c', v.color);
    card.innerHTML =
      '<div class="head"><span class="id"></span><span class="badge"></span></div>' +
      '<canvas width="170" height="170"></canvas>' +
      '<div class="vals"></div>' +
      '<div class="btns"><button class="iso" title="The node\'s button: announces leaving, goes silent, runs at its own base">Isolate</button>' +
      '<button class="radio" title="Cut its radio without telling the node (out of range / interference)">Radio on</button>' +
      '<button class="x" title="Power off and remove">×</button></div>';
    v.card = card;
    v.idEl = card.querySelector('.id');
    v.badge = card.querySelector('.badge');
    v.canvas = card.querySelector('canvas');
    v.vals = card.querySelector('.vals');
    v.btnIso = card.querySelector('.iso');
    v.btnRadio = card.querySelector('.radio');
    setupCanvas(v.canvas, 170, 170);
    v.btnIso.onclick = function () { M._sim_set_isolated(i, get(i, F.isolated) ? 0 : 1); };
    v.btnRadio.onclick = function () { M._sim_set_radio(i, get(i, F.radioOff) ? 1 : 0); };
    card.querySelector('.x').onclick = function () {
      M._sim_remove(i);
      card.remove();
      views[i] = null;
      updateLegend();
    };
    $('nodes').appendChild(card);
    views[i] = v;
    updateLegend();
  }

  function resetViews() {
    $('nodes').innerHTML = '';
    views = [];
    for (var i = 0; i < M._sim_count(); ++i) createView(i);
    samples = [];
    lastSimT = 0;
    logLines = [];
    $('log').textContent = '';
  }

  function updateLegend() {
    var html = '';
    views.forEach(function (v) {
      if (v) html += '<span><i style="background:' + v.color + '"></i>' + hex4(get(v.i, F.whoami)) + '</span>';
    });
    $('legend').innerHTML = html;
    buildLinks();
  }

  // ---- radio links: which pairs hear each other ------------------------------------
  function liveViews() { return views.filter(function (v) { return v; }); }

  function buildLinks() {
    var live = liveViews();
    var head = function (v) { return '<th style="color:' + v.color + '">' + hex4(get(v.i, F.whoami)) + '</th>'; };
    var html = '<table class="links"><tr><th></th>' + live.map(head).join('') + '</tr>';
    live.forEach(function (a) {
      html += '<tr>' + head(a);
      live.forEach(function (b) {
        if (a.i === b.i) { html += '<td class="self"></td>'; return; }
        html += '<td><input type="checkbox" data-a="' + a.i + '" data-b="' + b.i + '"' +
          (M._sim_get_link(a.i, b.i) ? ' checked' : '') + ' title="' + hex4(get(a.i, F.whoami)) + ' ↔ ' +
          hex4(get(b.i, F.whoami)) + '"></td>';
      });
      html += '</tr>';
    });
    $('links').innerHTML = live.length > 1 ? html + '</table>' : '<p class="hint">Add a second node.</p>';
  }

  function setAllLinks(fn) {
    var live = liveViews();
    for (var a = 0; a < live.length; ++a) {
      for (var b = a + 1; b < live.length; ++b) M._sim_set_link(live[a].i, live[b].i, fn(a, b) ? 1 : 0);
    }
    buildLinks();
  }

  function setupCanvas(c, w, h) {
    var dpr = window.devicePixelRatio || 1;
    c.width = Math.round(w * dpr);
    c.height = Math.round(h * dpr);
    c.style.width = w + 'px';
    c.style.height = h + 'px';
    c.getContext('2d').setTransform(dpr, 0, 0, dpr, 0, 0);
  }

  // ---- motor model (application side) -----------------------------------------------
  // Commanded position = phase / cyclesPerRev revolutions. With a finite
  // acceleration the shaft catches up with jumps instead of teleporting.
  function stepMotor(v, cmd, cmdVel, dt) {
    if (!v.motor || app.accel <= 0) {
      v.motor = { pos: cmd, vel: cmdVel };
      return;
    }
    var m = v.motor, a = app.accel;
    var n = Math.min(2000, Math.max(1, Math.ceil(dt / 0.002)));
    var h = dt / n;
    for (var k = 1; k <= n; ++k) {
      var c = cmd - cmdVel * (dt - k * h);
      var e = c - m.pos;
      e -= Math.round(e);                                  // shortest way round
      var corr = Math.min(Math.sqrt(2 * a * Math.abs(e)) * 0.9, Math.abs(e) / (2 * h));
      var vDes = cmdVel + (e < 0 ? -corr : corr);
      var dv = Math.max(-a * h, Math.min(a * h, vDes - m.vel));
      m.vel += dv;
      m.pos += m.vel * h;
    }
  }

  // ---- drawing ------------------------------------------------------------------------
  function drawGauge(v, st, cmdRev, now) {
    var c = v.canvas.getContext('2d');
    var W = 170, cx = W / 2, cy = W / 2, R = 72;
    c.clearRect(0, 0, W, W);
    var stColor = css(STATE_VAR[st]);
    c.lineWidth = 6;
    c.strokeStyle = stColor;
    c.beginPath(); c.arc(cx, cy, R + 4, 0, 2 * Math.PI); c.stroke();
    c.fillStyle = css('--gauge');
    c.beginPath(); c.arc(cx, cy, R, 0, 2 * Math.PI); c.fill();
    c.strokeStyle = css('--tick');
    for (var t = 0; t < 12; ++t) {
      var ang = t / 12 * 2 * Math.PI;
      var r0 = t % 3 === 0 ? R - 12 : R - 7;
      c.lineWidth = t % 3 === 0 ? 2 : 1;
      c.beginPath();
      c.moveTo(cx + Math.sin(ang) * r0, cy - Math.cos(ang) * r0);
      c.lineTo(cx + Math.sin(ang) * (R - 2), cy - Math.cos(ang) * (R - 2));
      c.stroke();
    }
    function needle(rev, len, width, color, dash) {
      var a = (rev - Math.floor(rev)) * 2 * Math.PI;
      c.save();
      c.strokeStyle = color; c.lineWidth = width; c.lineCap = 'round';
      if (dash) c.setLineDash(dash);
      c.beginPath(); c.moveTo(cx, cy);
      c.lineTo(cx + Math.sin(a) * len, cy - Math.cos(a) * len); c.stroke();
      c.restore();
    }
    if (app.accel > 0) needle(cmdRev, R - 6, 1.5, css('--muted'), [4, 3]);
    needle(v.motor ? v.motor.pos : cmdRev, R - 14, 5, v.color);
    c.fillStyle = v.color;
    c.beginPath(); c.arc(cx, cy, 6, 0, 2 * Math.PI); c.fill();
    // transmit flash
    var f = Math.max(0, 1 - (now - v.flash) / 250);
    c.fillStyle = f > 0 ? 'rgba(255,190,0,' + (0.3 + 0.7 * f) + ')' : css('--border');
    c.beginPath(); c.arc(W - 12, 12, 6, 0, 2 * Math.PI); c.fill();
  }

  function updateCard(v, rpm, bpm) {
    var i = v.i;
    var st = get(i, F.state) | 0;
    v.idEl.innerHTML = hex4(get(i, F.whoami)) + '<span class="slot">slot ' + get(i, F.slot) + '</span>';
    v.badge.textContent = STATES[st] + (get(i, F.ramping) ? ' ↗' : '');
    v.badge.style.background = css(STATE_VAR[st]);
    var iso = get(i, F.isolated), radioOff = get(i, F.radioOff);
    v.btnIso.textContent = iso ? 'Rejoin' : 'Isolate';
    v.btnIso.classList.toggle('on', !!iso);
    v.btnRadio.textContent = radioOff ? 'Radio off' : 'Radio on';
    v.btnRadio.classList.toggle('on', !!radioOff);
    var rows = [
      ['base', fmt(get(i, F.base), 3) + ' Hz'],
      ['target', fmt(get(i, F.target), 3) + ' Hz'],
      ['rate', fmt(get(i, F.rate), 3) + ' Hz'],
      ['phase corr.', fmt(get(i, F.corr), 3) + ' Hz'],
      ['motor', fmt(rpm, 2) + ' rpm'],
      ['MIDI', fmt(bpm, 2) + ' bpm'],
      ['phase vs group', fmt(v.offset, 3) + ' cyc'],
      ['motor lag', fmt(v.lagDeg, 1) + '°'],
      ['peers (direct)', get(i, F.peers) + ' (' + get(i, F.direct) + ')'],
      ['round / jumps', get(i, F.round) + ' / ' + get(i, F.epoch)],
      ['drift learnt', fmt(get(i, F.drift) * 1000, 2) + ' mHz'],
      ['tx / rx', get(i, F.tx) + ' / ' + get(i, F.rx)],
      ['clock drift', fmt(get(i, F.ppm), 1) + ' ppm']
    ];
    var html = '';
    rows.forEach(function (r) { html += '<span>' + r[0] + '</span><span>' + r[1] + '</span>'; });
    v.vals.innerHTML = html;
    return st;
  }

  function drawPlot() {
    var cv = $('plot');
    var w = cv.clientWidth, h = cv.clientHeight;
    if (cv._w !== w || cv._h !== h) { setupCanvas(cv, w, h); cv._w = w; cv._h = h; }
    var c = cv.getContext('2d');
    c.clearRect(0, 0, w, h);
    if (samples.length < 2) return;
    var tEnd = samples[samples.length - 1].t, tStart = tEnd - PLOT_WINDOW_S;
    var L = 58, Rm = 10, gap = 26;
    var ph = (h - gap - 20) / 2;
    var panels = [
      { y0: 4, key: 'rate', title: 'rate (Hz)', fixed: null },
      { y0: 4 + ph + gap, key: 'off', title: 'phase vs group (cycles)', fixed: 0.5 }
    ];
    var muted = css('--muted'), border = css('--border');
    c.font = '11px system-ui, sans-serif';
    panels.forEach(function (p) {
      var lo = Infinity, hi = -Infinity;
      if (p.fixed) { lo = -p.fixed; hi = p.fixed; } else {
        samples.forEach(function (s) {
          if (s.t < tStart) return;
          s[p.key].forEach(function (y) { if (y !== null) { lo = Math.min(lo, y); hi = Math.max(hi, y); } });
        });
        if (!isFinite(lo)) return;
        var pad = Math.max((hi - lo) * 0.1, Math.abs(hi) * 0.002 + 1e-3);
        lo -= pad; hi += pad;
      }
      function Y(y) { return p.y0 + ph - (y - lo) / (hi - lo) * ph; }
      function X(t) { return L + (t - tStart) / PLOT_WINDOW_S * (w - L - Rm); }
      c.strokeStyle = border; c.lineWidth = 1;
      c.strokeRect(L, p.y0, w - L - Rm, ph);
      c.fillStyle = muted;
      c.textAlign = 'right';
      for (var g = 0; g <= 4; ++g) {
        var yv = lo + (hi - lo) * g / 4;
        var yy = Y(yv);
        c.fillText(yv.toFixed(Math.abs(hi - lo) < 0.5 ? 3 : 2), L - 6, yy + 4);
        c.beginPath(); c.moveTo(L, yy); c.lineTo(w - Rm, yy); c.globalAlpha = 0.4; c.stroke(); c.globalAlpha = 1;
      }
      c.textAlign = 'left';
      c.fillText(p.title, L + 6, p.y0 + 13);
      c.save();
      c.beginPath(); c.rect(L, p.y0, w - L - Rm, ph); c.clip();
      views.forEach(function (v) {
        if (!v) return;
        c.strokeStyle = v.color; c.lineWidth = 1.6;
        c.beginPath();
        var pen = false;
        samples.forEach(function (s) {
          if (s.t < tStart - 1) return;
          var y = s[p.key][v.i];
          if (y === null || y === undefined) { pen = false; return; }
          if (!pen) { c.moveTo(X(s.t), Y(y)); pen = true; } else c.lineTo(X(s.t), Y(y));
        });
        c.stroke();
      });
      c.restore();
    });
    c.fillStyle = muted;
    c.textAlign = 'right';
    c.fillText('simulated time (s), last ' + PLOT_WINDOW_S + ' s  —  ' + tEnd.toFixed(1), w - Rm, h - 4);
  }

  // ---- main loop -------------------------------------------------------------------------
  function frame(tNow) {
    var dtReal = Math.min(0.1, Math.max(0, (tNow - lastFrame) / 1000));
    lastFrame = tNow;
    if (running) M._sim_advance(dtReal * 1000 * speed);
    var simT = M._sim_time_s();
    var dtSim = Math.max(0, simT - lastSimT);
    lastSimT = simT;

    // phase of each node relative to the mean of the synced group
    var live = views.filter(function (v) { return v; });
    var synced = live.filter(function (v) { return (get(v.i, F.state) | 0) === 1; });
    var ref = synced.length ? synced[0] : live[0];
    var meanOff = 0;
    if (ref) {
      synced.forEach(function (v) { meanOff += M._sim_phase_diff(v.i, ref.i); });
      if (synced.length) meanOff /= synced.length;
    }
    var spreadLo = Infinity, spreadHi = -Infinity;
    var sample = { t: simT, rate: [], off: [] };
    var nowMs = performance.now();

    live.forEach(function (v) {
      var i = v.i;
      var phase = get(i, F.phase), rate = get(i, F.rate);
      var cmd = phase / app.cpr, cmdVel = rate / app.cpr;
      if (dtSim > 0 || !v.motor) stepMotor(v, cmd, cmdVel, dtSim);
      var lag = cmd - v.motor.pos; lag -= Math.round(lag);
      v.lagDeg = lag * 360;
      v.offset = ref ? M._sim_phase_diff(i, ref.i) - meanOff : 0;
      var tx = get(i, F.tx);
      if (tx !== v.lastTx) { v.lastTx = tx; v.flash = nowMs; }
      var st = updateCard(v, rate * 60 / app.cpr, rate * 60 / app.cpb);
      drawGauge(v, st, cmd, nowMs);
      sample.rate[i] = rate;
      sample.off[i] = Math.abs(v.offset) < 1e6 ? v.offset : null;
      if (st === 1) { spreadLo = Math.min(spreadLo, v.offset); spreadHi = Math.max(spreadHi, v.offset); }
    });

    if (!samples.length || simT - samples[samples.length - 1].t >= PLOT_WINDOW_S / 800) {
      samples.push(sample);
      while (samples.length && samples[0].t < simT - PLOT_WINDOW_S - 2) samples.shift();
    } else if (simT < samples[samples.length - 1].t) {
      samples = [sample];
    }

    $('stTime').textContent = simT.toFixed(1) + ' s';
    $('stNodes').textContent = live.length;
    $('stPackets').textContent = M._sim_packets();
    if (synced.length >= 2 && ref) {
      var spread = spreadHi - spreadLo;
      var r = get(ref.i, F.rate) || 1;
      $('stSpread').textContent = spread.toFixed(4) + ' cyc = ' + (spread / r * 1000).toFixed(2) + ' ms';
    } else {
      $('stSpread').textContent = '-';
    }

    drainEvents();
    drawPlot();
    requestAnimationFrame(frame);
  }

  function drainEvents() {
    var added = false;
    for (;;) {
      var p = M._sim_next_event();
      var s = M.UTF8ToString(p);
      if (!s) break;
      logLines.unshift(s);
      added = true;
    }
    if (added) {
      if (logLines.length > 300) logLines.length = 300;
      $('log').textContent = logLines.join('\n');
    }
  }

  // ---- startup -------------------------------------------------------------------------------
  function start(module) {
    M = module;
    $('loading').remove();
    buildPanels();
    pushChannel();
    $('btnRun').onclick = function () {
      running = !running;
      $('btnRun').textContent = running ? 'Pause' : 'Run';
    };
    document.addEventListener('keydown', function (e) {
      if (e.code === 'Space' && e.target.tagName !== 'INPUT' && e.target.tagName !== 'SELECT') {
        e.preventDefault(); $('btnRun').click();
      }
    });
    $('speed').onchange = function () { speed = parseFloat($('speed').value); };
    $('btnAdd').onclick = function () {
      var t = $('whoInput').value.trim();
      var id = t ? parseInt(t, 16) & 0xffff : 0;
      addNode(id);
      $('whoInput').value = '';
    };
    $('btnAdd4').onclick = function () { for (var k = 0; k < 4; ++k) addNode(0); };
    $('btnReset').onclick = function () { M._sim_restart(); resetViews(); };
    $('links').addEventListener('change', function (e) {
      var t = e.target;
      if (t.dataset.a === undefined) return;
      M._sim_set_link(+t.dataset.a, +t.dataset.b, t.checked ? 1 : 0);
      buildLinks();  // mirror cell
    });
    $('btnLinksAll').onclick = function () { setAllLinks(function () { return true; }); };
    $('btnLinksChain').onclick = function () { setAllLinks(function (a, b) { return b === a + 1; }); };
    $('btnApply').onclick = applyConfig;
    $('btnDefaults').onclick = function () { $('preset').value = 'default'; setPreset('default'); };
    $('preset').onchange = function () { if ($('preset').value !== 'custom') setPreset($('preset').value); };
    window.addEventListener('resize', function () { $('plot')._w = 0; });

    app.cpr = round(M._sim_cfg_default(0));
    app.cpb = round(M._sim_cfg_default(0) / 2);
    APP[0].input.value = app.cpr;
    APP[1].input.value = app.cpb;
    for (var k = 0; k < 3; ++k) addNode(0);
    lastFrame = performance.now();
    requestAnimationFrame(frame);
  }

  return { start: start };
})();

Module['onRuntimeInitialized'] = function () { LOGOS_UI.start(Module); };
