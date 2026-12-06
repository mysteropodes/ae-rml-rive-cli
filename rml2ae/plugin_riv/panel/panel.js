// Rive Player Live: plays a .riv forward in real time beside After Effects, with its view model values editable, and
// sends those values to the Rive Player effect. A scripted simulation only runs forward: here it is never asked to
// jump in time, so editing stays real time whatever the script costs in the effect.
(function () {
  'use strict';
  var R = window.rive;
  var inCep = !!(window.__adobe_cep__ && window.cep && window.cep.fs);
  var $ = function (id) { return document.getElementById(id); };
  var cv = $('cv'), stage = $('stage'), msg = $('msg'), statusEl = $('status');

  var st = {
    bytes: null,        // Uint8Array of the .riv
    name: '',
    artboardIndex: 0,   // 0 = the file's default, n = the n-th (as in the effect)
    artboardName: undefined,
    rive: null,
    vmi: null,
    props: [],          // [{name, type, slot}] in view model order
    vals: {},           // name -> value set here (number | boolean | colour int | string)
    elapsed: 0,
    last: 0,
    frames: 0, fpsAt: 0,
    size: [1920, 1080],
  };
  var SLOTS = { number: 12, boolean: 6, color: 4 };
  var LETTER = { number: 'N', boolean: 'B', color: 'C' };

  function status(text, err) { statusEl.textContent = text || ''; statusEl.className = err ? 'err' : 'dim'; }
  function say(text) { msg.textContent = text || ''; msg.style.display = text ? 'flex' : 'none'; }

  // ---- host bridge
  function host(script, done) {
    if (!inCep) { done('ERR:not running inside After Effects'); return; }
    window.__adobe_cep__.evalScript(script, function (res) { done(res === 'EvalScript error.' ? 'ERR:script error in After Effects' : String(res)); });
  }
  function readFileBytes(path) {
    var r = window.cep.fs.readFile(path, window.cep.encoding.Base64);
    if (r.err) return null;
    var bin = atob(r.data), out = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  function sysPath(type) {
    var p = decodeURI(window.__adobe_cep__.getSystemPath(type));
    p = p.replace(/^file:\/\/\/([A-Za-z]:)/, '$1').replace(/^file:\/\//, '');
    return p;
  }
  // ---- native window: inside After Effects the preview plays in rv_live, a floating window using the plugin's own
  // renderer (the panel's Chromium is too slow for heavy files). The panel drives it through live.tsv and reads
  // live-state.tsv back; see tools/rv_live.mm.
  var nat = { on: inCep, dir: '', path: '', restart: 1, quit: 1, playing: true, listed: '', writeTimer: 0, launched: 0 };
  if (nat.on) { try { nat.dir = sysPath('userData') + '/RivePlayer'; } catch (e) { nat.on = false; } }
  function natText(v, type) {
    if (type === 'boolean') return v ? 'true' : 'false';
    if (type === 'color') { var h = (Number(v) >>> 0).toString(16); while (h.length < 8) h = '0' + h; return h; }
    return String(v);
  }
  function natWriteNow() {
    nat.writeTimer = 0;
    var t = 'path\t' + nat.path + '\nartboard\t' + st.artboardIndex + '\nplaying\t' + (nat.playing ? 1 : 0) + '\nrestart\t' + nat.restart +
      '\nquit\t' + nat.quit + '\nscale\t' + (parseFloat($('res').value) || 0.5) + '\n';
    st.props.forEach(function (p) { if (p.name in st.vals && p.type !== 'trigger') t += 'v\t' + p.name + '\t' + natText(st.vals[p.name], p.type) + '\n'; });
    window.cep.fs.writeFile(nat.dir + '/live.tsv', t);
  }
  function natWrite() { if (!nat.writeTimer) nat.writeTimer = setTimeout(natWriteNow, 16); }
  function natLaunch() {
    var now = Date.now();
    if (now - nat.launched < 3000) return;
    nat.launched = now;
    host('rvlLaunch()', function (res) {
      if (res.indexOf('ERR:') !== 0) return;
      // no native window on this machine (not installed, or Windows): draw in the panel with the web runtime
      var path = nat.path, pending = nat.pending;
      nat.on = false; nat.path = ''; nat.pending = null;
      cv.style.display = ''; stage.style.minHeight = '';
      wasmReady(); layoutCanvas(); requestAnimationFrame(tick);
      var bytes = readFileBytes(path);
      if (!bytes) { status('Cannot read ' + path, true); return; }
      load(bytes, path.replace(/^.*[\/\\]/, ''), st.artboardIndex);
      if (pending) var wait = setInterval(function () { if (!st.rive) return; clearInterval(wait); pending(); }, 50);
      status('Preview window not installed: drawing in the panel');
    });
  }
  function natLoad(path, artboardIndex) {
    nat.path = path; nat.listed = ''; nat.playing = true; nat.restart++;
    st.name = path.replace(/^.*[\/\\]/, ''); st.artboardIndex = artboardIndex || 0; st.vals = {}; st.props = [];
    $('file').textContent = st.name; $('file').title = path;
    $('props').textContent = '';
    $('play').textContent = 'Pause';
    say('Opening the preview window…');
    natWriteNow();
    natLaunch();
  }
  function natPoll() {
    if (!nat.path) return;
    var r = window.cep.fs.readFile(nat.dir + '/live-state.tsv');
    if (r.err) { natLaunch(); return; }
    var d = { p: [] };
    r.data.split('\n').forEach(function (line) {
      var a = line.split('\t');
      if (a[0] === 'p') d.p.push({ name: a[1], type: a[2] === 'enum' ? 'enumType' : a[2], value: a[3] });
      else if (a[0]) d[a[0]] = a.slice(1);
    });
    if (d.closed) { say('The preview window is closed. Restart reopens it.'); $('fps').textContent = ''; return; }
    if (!d.file || d.file[0] !== nat.path) return;
    if (d.error) { say(d.error[0]); return; }
    $('fps').textContent = (d.fps ? d.fps[0] : '0') + ' fps';
    $('clock').textContent = (d.time ? parseFloat(d.time[0]).toFixed(2) : '0.00') + ' s';
    if (d.size) st.size = [parseFloat(d.size[0]), parseFloat(d.size[1])];
    var key = nat.path + '|' + st.artboardIndex + '|' + d.p.length;
    if (nat.listed !== key) {
      nat.listed = key;
      say('The preview plays in the floating “Rive Player Live” window.');
      listProps(d.p.map(function (q) {
        var v = q.value;
        if (q.type === 'number') v = parseFloat(q.value) || 0;
        else if (q.type === 'boolean') v = q.value === 'true';
        else if (q.type === 'color') v = parseInt(q.value, 16) >>> 0;
        return { name: q.name, type: q.type, value: v };
      }));
      if (nat.pending) { nat.pending(); nat.pending = null; natWrite(); }
    }
  }
  function wasmReady() {
    if (!inCep) { R.RuntimeLoader.setWasmUrl('lib/rive.wasm'); return; }
    // a panel is a file:// page: hand the runtime its wasm as a blob instead of a file URL it may not fetch
    var dir = decodeURIComponent(location.pathname).replace(/\/[^\/]*$/, '');
    if (/^\/[A-Za-z]:\//.test(dir)) dir = dir.substring(1);
    var b = readFileBytes(dir + '/lib/rive.wasm');
    R.RuntimeLoader.setWasmUrl(b ? URL.createObjectURL(new Blob([b], { type: 'application/wasm' })) : 'lib/rive.wasm');
  }

  // ---- playback
  function layoutCanvas() {
    var w = stage.clientWidth, ratio = st.size[1] / st.size[0];
    var maxH = Math.max(80, Math.floor(document.body.clientHeight * 0.5));
    var h = Math.round(w * ratio);
    if (h > maxH) { h = maxH; w = Math.round(h / ratio); }
    cv.style.width = w + 'px'; cv.style.height = h + 'px';
    // the drawing surface follows the Res menu: a fraction of the artboard's size, never more than the panel shows
    var scale = parseFloat($('res').value) || 1;
    var px = Math.min(st.size[0] * scale, w * (window.devicePixelRatio || 1));
    st.surface = [Math.round(px), Math.round(px * ratio)];
    if (st.rive) { try { st.rive.resizeDrawingSurfaceToCanvas(Math.max(0.05, px / Math.max(1, w))); } catch (e) {} }
  }
  function start() {
    if (st.rive) { try { st.rive.cleanup(); } catch (e) {} st.rive = null; st.vmi = null; }
    if (!st.bytes) return;
    say('Loading…');
    st.elapsed = 0; st.last = 0;
    var first = true;
    var r = new R.Rive({
      buffer: st.bytes.buffer.slice(st.bytes.byteOffset, st.bytes.byteOffset + st.bytes.byteLength),
      canvas: cv,
      artboard: st.artboardName,
      autoplay: false,
      autoBind: true,
      layout: new R.Layout({ fit: R.Fit.Contain }),
      onLoad: function () {
        if (!first) return;
        first = false;
        var sm = r.stateMachineNames || [];
        var b = r.bounds;
        if (b) st.size = [Math.max(1, b.maxX - b.minX), Math.max(1, b.maxY - b.minY)];
        st.rive = r;
        layoutCanvas();
        if (sm.length) r.play(sm[0]); else r.play();
        st.vmi = r.viewModelInstance || null;
        listProps();
        applyAll();
        say('');
        $('play').textContent = 'Pause';
      },
      onLoadError: function (e) { say('This file could not be loaded.'); status(String((e && e.data) || e), true); },
    });
    r.on(R.EventType.Advance, function () { st.frames++; });
  }
  function resolveArtboard(done) {
    // the effect numbers artboards in file order; the runtime wants a name
    st.artboardName = undefined;
    if (!st.artboardIndex) { done(); return; }
    var probe = new R.RiveFile({ buffer: st.bytes.buffer.slice(st.bytes.byteOffset, st.bytes.byteOffset + st.bytes.byteLength), onLoad: function () {
      try {
        var f = probe.getInstance();
        var a = f.artboardByIndex(st.artboardIndex - 1);
        if (a) { st.artboardName = a.name; a.delete(); }
      } catch (e) {}
      try { probe.cleanup(); } catch (e2) {}
      done();
    }, onLoadError: function () { done(); } });
    probe.init();
  }
  function load(bytes, name, artboardIndex) {
    st.bytes = bytes; st.name = name; st.artboardIndex = artboardIndex || 0; st.vals = {};
    $('file').textContent = name; $('file').title = name;
    resolveArtboard(start);
  }
  function tick(now) {
    requestAnimationFrame(tick);
    var playing = st.rive && st.rive.isPlaying;
    if (playing && st.last) st.elapsed += Math.min(0.25, (now - st.last) / 1000);
    st.last = now;
    $('clock').textContent = st.elapsed.toFixed(2) + ' s';
    if (now - st.fpsAt >= 1000) {
      st.fps = st.rive ? Math.round(st.frames * 1000 / (now - st.fpsAt)) : 0;
      $('fps').textContent = st.rive ? st.fps + ' fps' : '';
      diag();
      st.frames = 0; st.fpsAt = now;
    }
  }

  // ---- diagnostics: one line every 5 s in RivePlayer/live-panel.log, beside the plugin's log
  var diagAt = 0, gpuName = null;
  function diag() {
    if (!inCep || !st.rive) return;
    var now = Date.now();
    if (now - diagAt < 5000) return;
    diagAt = now;
    try {
      if (gpuName === null) {
        var gl = document.createElement('canvas').getContext('webgl2');
        var ext = gl && gl.getExtension('WEBGL_debug_renderer_info');
        gpuName = gl ? String(ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER)) : 'no webgl2';
      }
      var dir = sysPath('userData') + '/RivePlayer';
      var path = dir + '/live-panel.log';
      var old = window.cep.fs.readFile(path);
      var text = (old.err ? '' : old.data);
      if (text.length > 60000) text = text.substring(text.length - 30000);
      text += new Date().toISOString() + '  ' + st.name + '  ' + st.fps + ' fps  surface ' + (st.surface || []).join('x') +
        '  dpr ' + window.devicePixelRatio + '  ' + gpuName + '  ' + navigator.userAgent.replace(/^.*(Chrome\/[0-9.]+).*$/, '$1') + '\n';
      window.cep.fs.writeFile(path, text);
    } catch (e) {}
  }

  // ---- view model
  function accessor(p) {
    var v = st.vmi;
    if (!v) return null;
    if (p.type === 'number') return v.number(p.name);
    if (p.type === 'boolean') return v.boolean(p.name);
    if (p.type === 'color') return v.color(p.name);
    if (p.type === 'string') return v.string(p.name);
    if (p.type === 'enumType') return v.enum(p.name);
    if (p.type === 'trigger') return v.trigger(p.name);
    return null;
  }
  function setValue(p, value) {
    st.vals[p.name] = value;
    if (nat.on) natWrite();
    else { var a = accessor(p); if (a) { try { a.value = value; } catch (e) {} } }
    scheduleAuto();
  }
  function applyAll() {
    if (nat.on) return;
    st.props.forEach(function (p) {
      if (!(p.name in st.vals)) return;
      var a = accessor(p);
      if (a) { try { a.value = st.vals[p.name]; } catch (e) {} }
    });
  }
  function hex2(n) { n = Math.max(0, Math.min(255, Math.round(n))); return (n < 16 ? '0' : '') + n.toString(16); }
  function colourHex(argb) { return '#' + hex2((argb >> 16) & 255) + hex2((argb >> 8) & 255) + hex2(argb & 255); }
  function fmt(v) {
    if (!isFinite(v)) return '0';
    var a = Math.abs(v);
    return String(+v.toFixed(a >= 100 ? 1 : a >= 10 ? 2 : 3));
  }
  // The slider's span is guessed from the default value (a view model property carries no range): 0..1 for small
  // values, 0..twice the default otherwise, symmetric around 0 when the default is 0 or negative. A value typed or
  // dragged outside widens it.
  function guessRange(d) {
    var a = Math.abs(d);
    if (d < 0) return [-2 * a, 2 * a];
    if (a === 0) return [-10, 10];
    if (a <= 1) return [0, Math.max(1, 2 * a)];
    return [0, 2 * a];
  }
  function numberField(p, initial, row) {
    var def = (typeof p.initial === 'number' && isFinite(p.initial)) ? p.initial : initial;
    var range = guessRange(def);
    var value = initial;
    var slider = document.createElement('input');
    slider.type = 'range'; slider.className = 'slide'; slider.step = 'any';
    slider.setAttribute('aria-label', p.name + ' slider');
    var el = document.createElement('input');
    el.className = 'num'; el.type = 'text'; el.spellcheck = false;
    el.setAttribute('aria-label', p.name);
    var widen = function (v) {
      if (v < range[0]) range[0] = v;
      if (v > range[1]) range[1] = v;
      slider.min = range[0]; slider.max = range[1];
    };
    var show = function (v) { value = v; widen(v); slider.value = v; el.value = fmt(v); };
    var commit = function (v) { if (!isFinite(v)) return; show(v); setValue(p, v); };
    show(initial);
    slider.addEventListener('input', function () { var v = parseFloat(slider.value); value = v; el.value = fmt(v); setValue(p, v); });
    slider.addEventListener('dblclick', function () { commit(def); });
    slider.title = 'Double-click: back to ' + fmt(def);
    // scrubbing on the name or the number, as in After Effects: the whole span in 300 px, Shift x10, Alt (or Cmd) x0.1
    var scrub = function (target, focusOnClick) {
      var drag = null;
      target.addEventListener('pointerdown', function (e) {
        if (e.button !== 0 || document.activeElement === el) return;
        e.preventDefault();
        drag = { x: e.clientX, v: value, moved: false, unit: (range[1] - range[0]) / 300 };
        try { target.setPointerCapture(e.pointerId); } catch (x) {}
      });
      target.addEventListener('pointermove', function (e) {
        if (!drag) return;
        var dx = e.clientX - drag.x;
        if (!drag.moved && Math.abs(dx) < 2) return;
        drag.moved = true;
        commit(drag.v + dx * drag.unit * (e.shiftKey ? 10 : (e.altKey || e.metaKey) ? 0.1 : 1));
      });
      var end = function (e) {
        if (!drag) return;
        var moved = drag.moved; drag = null;
        try { target.releasePointerCapture(e.pointerId); } catch (x) {}
        if (!moved && focusOnClick) { el.focus(); el.select(); }
      };
      target.addEventListener('pointerup', end);
      target.addEventListener('pointercancel', end);
    };
    scrub(el, true);
    var label = row.querySelector('.name');
    if (label) { label.classList.add('scrub'); scrub(label, false); }
    el.addEventListener('click', function () { if (document.activeElement !== el) { el.focus(); el.select(); } });
    el.addEventListener('keydown', function (e) {
      e.stopPropagation();
      if (e.key === 'Enter') { commit(parseFloat(el.value.replace(',', '.'))); el.blur(); }
      else if (e.key === 'Escape') { el.value = fmt(value); el.blur(); }
      else if (e.key === 'ArrowUp' || e.key === 'ArrowDown') {
        e.preventDefault();
        commit(value + (e.key === 'ArrowUp' ? 1 : -1) * (range[1] - range[0]) / 100 * (e.shiftKey ? 10 : 1));
      }
    });
    el.addEventListener('blur', function () { var v = parseFloat(el.value.replace(',', '.')); if (isFinite(v) && v !== value) commit(v); else el.value = fmt(value); });
    p.show = show;
    var box = document.createElement('span');
    box.className = 'numbox';
    box.appendChild(slider); box.appendChild(el);
    return box;
  }
  // given: [{name, type, value}] from the native window; without it the list comes from the web runtime's instance
  function listProps(given) {
    var box = $('props');
    box.textContent = '';
    st.props = [];
    var v = st.vmi;
    var list = given || (v ? (v.properties || []) : null);
    if (!list || !list.length) { var none = document.createElement('div'); none.className = 'dim'; none.textContent = 'This artboard has no view model.'; box.appendChild(none); return; }
    var count = { number: 0, boolean: 0, color: 0 };
    list.forEach(function (d) {
      var p = { name: d.name, type: d.type, slot: -1, initial: d.value };
      if (!(given ? /^(number|boolean|color)$/ : /^(number|boolean|color|enumType|trigger)$/).test(p.type)) return;
      if (p.type in count) { p.slot = count[p.type] < SLOTS[p.type] ? count[p.type] : -1; count[p.type]++; }
      st.props.push(p);
      var a = given ? null : accessor(p);
      var row = document.createElement('div');
      row.className = 'row' + (p.type in count && p.slot < 0 ? ' off' : '');
      var slot = document.createElement('span');
      slot.className = 'slot';
      slot.textContent = p.slot >= 0 ? LETTER[p.type] + (p.slot + 1) : (p.type in count ? '—' : '');
      slot.title = p.slot >= 0 ? 'Effect parameter ' + slot.textContent : (p.type in count ? 'The effect has no parameter left for this one: preview only' : 'Preview only');
      var name = document.createElement('span');
      name.className = 'name'; name.textContent = p.name; name.title = p.name;
      row.appendChild(slot); row.appendChild(name);
      var cur = (p.name in st.vals) ? st.vals[p.name] : (given ? d.value : (a && p.type !== 'trigger' ? a.value : undefined));
      var input;
      if (p.type === 'number') input = numberField(p, Number(cur) || 0, row);
      else if (p.type === 'boolean') {
        input = document.createElement('input'); input.type = 'checkbox'; input.checked = !!cur;
        input.addEventListener('change', function () { setValue(p, input.checked); });
        p.show = function (x) { input.checked = !!x; };
      } else if (p.type === 'color') {
        input = document.createElement('input'); input.type = 'color'; input.value = colourHex(Number(cur) || 0);
        var alpha = ((Number(cur) || 0) >>> 24) & 255;
        input.addEventListener('input', function () { setValue(p, ((alpha << 24) | parseInt(input.value.substring(1), 16)) >>> 0); });
        p.show = function (x) { alpha = (x >>> 24) & 255; input.value = colourHex(x); };
      } else if (p.type === 'enumType') {
        input = document.createElement('select');
        ((a && a.values) || []).forEach(function (o) { var op = document.createElement('option'); op.textContent = o; input.appendChild(op); });
        input.value = cur;
        input.addEventListener('change', function () { setValue(p, input.value); });
      } else {
        input = document.createElement('button'); input.textContent = 'Fire';
        input.addEventListener('click', function () { var t = accessor(p); if (t) t.trigger(); });
      }
      if (p.type !== 'number') input.setAttribute('aria-label', p.name);
      row.appendChild(input);
      box.appendChild(row);
    });
  }

  // ---- After Effects
  function slotsOf(type) { return st.props.filter(function (p) { return p.type === type && p.slot >= 0; }).sort(function (a, b) { return a.slot - b.slot; }); }
  function current(p) { if (p.name in st.vals) return st.vals[p.name]; if (nat.on) return p.initial; var a = accessor(p); return a ? a.value : undefined; }
  function send(quiet) {
    if (!st.props.length) { status('Nothing to send', true); return; }
    var only = quiet ? function (p) { return p.name in st.vals; } : function () { return true; };
    var n = slotsOf('number').map(function (p) { return only(p) ? String(Number(current(p))) : ''; });
    var b = slotsOf('boolean').map(function (p) { return only(p) ? (current(p) ? '1' : '0') : ''; });
    var c = slotsOf('color').map(function (p) {
      if (!only(p)) return '';
      var x = Number(current(p)) >>> 0;
      return [((x >> 16) & 255) / 255, ((x >> 8) & 255) / 255, (x & 255) / 255, ((x >>> 24) & 255) / 255].join('/');
    });
    host('rvlWrite("' + n.join(',') + '","' + b.join(',') + '","' + c.join(',') + '",' + ($('keys').checked ? 1 : 0) + ')', function (res) {
      if (res.indexOf('ERR:') === 0) status(res.substring(4), true);
      else status('Sent ' + res.substring(3));
    });
  }
  var autoTimer = 0;
  function scheduleAuto() {
    if (!$('auto').checked || autoTimer) return;
    autoTimer = setTimeout(function () { autoTimer = 0; send(true); }, 200);
  }
  function fromLayer() {
    host('rvlRead()', function (res) {
      if (res.indexOf('ERR:') === 0) { status(res.substring(4), true); return; }
      var d;
      try { d = JSON.parse(res); } catch (e) { status('Unreadable answer from After Effects', true); return; }
      if (!d.path) { status('The effect on “' + d.layer + '” has no source yet', true); return; }
      if (!/\.riv$/i.test(d.path)) { status('The source is a project folder: the panel reads .riv files only', true); return; }
      var adopt = function () {
        slotsOf('number').forEach(function (p) { var v = d.n[p.slot]; st.vals[p.name] = v; if (p.show) p.show(v); });
        slotsOf('boolean').forEach(function (p) { var v = !!d.b[p.slot]; st.vals[p.name] = v; if (p.show) p.show(v); });
        slotsOf('color').forEach(function (p) {
          var q = d.c[p.slot];
          var v = ((Math.round(q[3] * 255) << 24) | (Math.round(q[0] * 255) << 16) | (Math.round(q[1] * 255) << 8) | Math.round(q[2] * 255)) >>> 0;
          st.vals[p.name] = v; if (p.show) p.show(v);
        });
        applyAll();
        status('Loaded from “' + d.layer + '”');
      };
      // the effect's values become the starting values, once the properties are known
      if (nat.on) { nat.pending = adopt; natLoad(d.path, d.artboard); return; }
      var bytes = readFileBytes(d.path);
      if (!bytes) { status('Cannot read ' + d.path, true); return; }
      load(bytes, d.path.replace(/^.*[\/\\]/, ''), d.artboard);
      var wait = setInterval(function () { if (!st.rive) return; clearInterval(wait); adopt(); }, 50);
    });
  }

  // ---- wiring
  $('play').addEventListener('click', function () {
    if (nat.on) { if (!nat.path) return; nat.playing = !nat.playing; this.textContent = nat.playing ? 'Pause' : 'Play'; natWrite(); return; }
    if (!st.rive) return;
    if (st.rive.isPlaying) { st.rive.pause(); this.textContent = 'Play'; } else { st.rive.play(); this.textContent = 'Pause'; }
  });
  $('restart').addEventListener('click', function () {
    if (nat.on) { if (!nat.path) return; nat.restart++; nat.playing = true; $('play').textContent = 'Pause'; natWriteNow(); natLaunch(); return; }
    if (st.bytes) start();
  });
  $('send').addEventListener('click', function () { send(false); });
  $('fromLayer').addEventListener('click', fromLayer);
  $('open').addEventListener('click', function () {
    if (nat.on) {
      var r = window.cep.fs.showOpenDialogEx(false, false, 'Open a .riv file', '', ['riv']);
      if (r && !r.err && r.data && r.data.length) { natLoad(r.data[0], 0); status(''); }
      return;
    }
    $('pick').click();
  });
  $('pick').addEventListener('change', function () {
    var f = this.files && this.files[0];
    if (!f) return;
    var rd = new FileReader();
    rd.onload = function () { load(new Uint8Array(rd.result), f.name, 0); status(''); };
    rd.readAsArrayBuffer(f);
    this.value = '';
  });
  document.addEventListener('keydown', function (e) { if (e.key === ' ' && !/^(INPUT|SELECT|BUTTON)$/.test(e.target.tagName)) { e.preventDefault(); $('play').click(); } });
  window.addEventListener('resize', layoutCanvas);
  $('res').addEventListener('change', function () { if (nat.on) natWrite(); else layoutCanvas(); });
  if (!inCep) { $('fromLayer').disabled = true; $('fromLayer').title = 'Only inside After Effects'; }

  if (nat.on) {
    // controls only: the picture is in the native window
    cv.style.display = 'none';
    stage.style.minHeight = '44px';
    setInterval(function () { if (nat.on) natPoll(); }, 300);
    setInterval(function () { if (nat.on && nat.path) natWrite(); }, 4000);   // heartbeat: the window closes itself without it
    window.addEventListener('beforeunload', function () { nat.quit++; try { natWriteNow(); } catch (e) {} });
  } else {
    wasmReady();
    layoutCanvas();
    requestAnimationFrame(tick);
  }
  // outside After Effects (development): ?file=url loads a .riv served beside the page
  var q = /[?&]file=([^&]+)/.exec(location.search);
  if (q) fetch(decodeURIComponent(q[1])).then(function (r) { return r.arrayBuffer(); }).then(function (b) { load(new Uint8Array(b), decodeURIComponent(q[1]).replace(/^.*\//, ''), 0); });
  window.__rvl = st;   // for debugging
})();
