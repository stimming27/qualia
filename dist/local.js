// Local WAV source for Mixing Coach.
// Raw audio stays in memory for this visit. Only file metadata, ranges and measurements are saved.
// Depends on measure.js (parseWav, measureRange, measurementFeedback) and on app.js globals at call time.

let loaded = null;      // { id, channels, sampleRate, duration } for the selected file
let loadToken = 0;      // increases with every load so a stale load can be ignored
let decoding = false;
let localError = '';

function localReady() {
  return Boolean(loaded && state.local.sourceId && loaded.id === state.local.sourceId);
}
function localMode() {
  return coach === 'Mixing' && configuration.source === 'local';
}
function rangeKey(c) {
  return (c.source === 'local' ? c.sourceId + ':' : '') + c.start + '-' + c.end;
}
function secondsRange(c) {
  return Number(c.start).toFixed(3) + '–' + Number(c.end).toFixed(3) + ' s';
}
function sourceFamily(id) {
  const seen = new Set();
  while (id && state.sources[id]?.revisionOf && !seen.has(id)) {
    seen.add(id);
    id = state.sources[id].revisionOf;
  }
  return id;
}
function sourceDetails(src) {
  const rate = src.sampleRate % 1000 ? (src.sampleRate / 1000).toFixed(1) : src.sampleRate / 1000;
  const channels = src.channelCount === 1 ? 'mono' : src.channelCount === 2 ? 'stereo' : src.channelCount + ' channels';
  const depth = src.format === 'float' ? src.bitDepth + '-bit float' : src.bitDepth + '-bit';
  return rate + ' kHz · ' + depth + ' · ' + channels + ' · ' + src.duration.toFixed(3) + ' s · ID ' + src.id.slice(0, 8);
}

// ---------- Settings panel ----------

function sourceChoice() {
  const local = configuration.source === 'local';
  return '<div class="eyebrow">Audio</div><div class="row sourceChoice" role="group" aria-label="Audio source">' +
    '<button class="' + (local ? '' : 'on') + '" aria-pressed="' + !local + '" onclick="chooseSource(\'demo\')">Demo</button>' +
    '<button class="' + (local ? 'on' : '') + '" aria-pressed="' + local + '" onclick="chooseSource(\'local\')">Local WAV</button></div>';
}

function chooseSource(kind) {
  if (capturing) return;
  pause();
  position = 0;
  configuration.source = kind === 'local' ? 'local' : 'demo';
  configuration.b = false;
  state.views[coach] = configuration;
  syncRange();
  renderSettings();
}

function localSettings() {
  const src = state.sources[state.local.sourceId];
  const ready = localReady();
  let html = '<div class="eyebrow">Bounce</div>';
  if (src) {
    const parent = state.sources[src.revisionOf];
    html += '<div class="context localFile"><strong>' + esc(src.name) + '</strong><small>' + esc(sourceDetails(src)) + '</small>' +
      (parent ? '<small>Revision of ' + esc(parent.name) + '</small>' : '') + '</div>';
    if (!ready) html += '<p class="note">Reselect this file to play it and capture new takes. Saved measurements stay available.</p>';
  }
  html += '<label class="filePick"><span>' + (src ? (ready ? 'Load a revised bounce' : 'Reselect or choose a WAV') : 'Choose a WAV file') + '</span>' +
    '<input type="file" id="wavFile" accept=".wav,.wave,audio/wav,audio/x-wav,audio/wave" onchange="pickFile(this)"></label>';
  if (src) {
    html += '<label class="checkline"><input type="checkbox" id="asRevision" ' + (state.local.asRevision !== false ? 'checked' : '') +
      ' onchange="state.local.asRevision=this.checked;persist()">Treat a different file as a revision of this one</label>';
  }
  html += '<p class="note" id="decodeStatus" role="status">' + esc(decoding ? 'Reading file…' : localError) + '</p>';
  html += styleField();
  if (ready) html += localRangeUI() + waveBlock();
  html += '<p class="note" id="help"></p><button class="primary" id="listen" onclick="analyze()"></button>';
  return html;
}

function localRangeUI() {
  const c = configuration, l = state.local;
  let html = '<div class="timeline"><div class="between"><button id="loop" aria-label="Range" aria-pressed="' + c.cycle + '" onclick="toggleLocalRange()">' +
    icon('loop') + 'Range ' + (c.cycle ? 'on' : 'off') + '</button><small>File ' + loaded.duration.toFixed(3) + ' s</small></div>';
  if (c.cycle) {
    html += '<div class="rangeInputs"><label>Start (s)<input id="rangeStart" type="number" inputmode="decimal" min="0" step="0.001" value="' + c.start + '" onchange="setLocalRange()"></label>' +
      '<label>End (s)<input id="rangeEnd" type="number" inputmode="decimal" min="0" step="0.001" value="' + c.end + '" onchange="setLocalRange()"></label></div>' +
      '<div class="chips">' + button('Whole file', 'wholeFile()') + '</div>';
  } else {
    html += '<div class="chips">' + button('Mark start here', 'markRange("start")') + button('Mark end here', 'markRange("end")') + '</div>' +
      '<p class="note">Marked range ' + esc(secondsRange(l)) + '. Turn Range on to capture it.</p>';
  }
  html += '<div class="between rangeLine"><span id="barLabel">' + (c.cycle ? secondsRange(c) : 'From playhead to stop') + '</span></div>' +
    '<label class="nameField">' + icon('edit') + '<input id="rangeName" aria-label="Optional capture name" placeholder="' + esc(defaultName(c)) +
    '" value="' + esc(draftName(c)) + '" maxlength="80" oninput="renameRange(this)"></label></div>';
  return html;
}

function useLocalAudio() {
  const c = configuration;
  loadPlayback(loaded.channels, loaded.sampleRate, c.cycle ? c.start : 0, c.cycle ? c.end : loaded.duration);
}

function applyLocalRange(start, end, cycle) {
  pause();
  position = 0;
  const round = n => Math.round(n * 1e6) / 1e6;
  Object.assign(state.local, { start: round(start), end: round(end), cycle });
  syncRange();
  renderSettings();
}

function setLocalRange() {
  const d = loaded.duration;
  const a = Number($('rangeStart').value), b = Number($('rangeEnd').value);
  if (!Number.isFinite(a) || !Number.isFinite(b) || a < 0 || b > d + 1e-9 || b - a < 0.1) {
    notify('Choose a range of at least 0.1 s inside the file');
    return renderSettings();
  }
  applyLocalRange(a, b, true);
}

function wholeFile() {
  applyLocalRange(0, loaded.duration, true);
}

function toggleLocalRange() {
  const l = state.local, valid = l.end - l.start >= 0.1 && l.end <= loaded.duration + 1e-9;
  if (l.cycle) applyLocalRange(l.start, l.end, false);
  else if (valid) applyLocalRange(l.start, l.end, true);
  else applyLocalRange(0, loaded.duration, true);
}

function markRange(which) {
  const at = Math.max(0, Math.min(loaded.duration, offset + readPosition()));
  const l = state.local;
  if (which === 'start') {
    l.start = at;
    if (l.end - l.start < 0.1) l.end = loaded.duration;
  } else {
    l.end = at;
    if (l.end - l.start < 0.1) l.start = 0;
  }
  persist();
  notify((which === 'start' ? 'Start' : 'End') + ' marked at ' + at.toFixed(3) + ' s');
  renderSettings();
}

function updateFootnote() {
  const local = localMode();
  $('footnote').textContent = local ? 'Local WAV · Audio stays on this device · Measured sample peak and RMS' : 'Demo · Synthesized audio & sample advice';
}

// ---------- Loading a file ----------

async function hashBytes(bytes) {
  if (globalThis.crypto?.subtle) {
    const digest = await crypto.subtle.digest('SHA-256', bytes);
    return Array.from(new Uint8Array(digest).slice(0, 12), b => b.toString(16).padStart(2, '0')).join('');
  }
  // Fallback where Web Crypto is unavailable: FNV-1a over the bytes plus the size.
  let h = 0x811c9dc5;
  const view = new Uint8Array(bytes);
  for (let i = 0; i < view.length; i++) h = Math.imul(h ^ view[i], 0x01000193) >>> 0;
  return 'f' + h.toString(16).padStart(8, '0') + view.length.toString(16);
}

async function pickFile(input) {
  const file = input.files && input.files[0];
  input.value = '';
  if (!file) return; // the dialog was cancelled: nothing changes
  const token = ++loadToken;
  decoding = true;
  localError = '';
  if ($('decodeStatus')) $('decodeStatus').textContent = 'Reading ' + file.name + '…';
  try {
    const bytes = await file.arrayBuffer();
    if (token !== loadToken) return;
    const wav = parseWav(bytes);
    const id = await hashBytes(bytes);
    if (token !== loadToken) return;
    pause();
    registerSource(file, wav, id);
    loaded = { id, channels: wav.channels, sampleRate: wav.sampleRate, duration: wav.frames / wav.sampleRate };
    notify('Loaded ' + file.name);
  } catch (error) {
    if (token !== loadToken) return;
    localError = error && error.name === 'WavError' ? error.message : 'This file could not be read. Choose a WAV bounce.';
    notify(localError);
  } finally {
    if (token === loadToken) {
      decoding = false;
      persist();
      if (localMode() && !capturing) renderSettings();
    }
  }
}

function registerSource(file, wav, id) {
  const previous = state.local.sourceId;
  const duration = wav.frames / wav.sampleRate;
  if (!state.sources[id]) {
    state.sources[id] = {
      id, name: file.name, size: file.size, lastModified: file.lastModified,
      sampleRate: wav.sampleRate, channelCount: wav.channels.length, bitDepth: wav.bitDepth, format: wav.format,
      frames: wav.frames, duration, added: Date.now(),
      revisionOf: previous && previous !== id && state.local.asRevision !== false ? previous : null
    };
  }
  const l = state.local;
  l.sourceId = id;
  // Keep the current range when it fits, so a revision is measured over the same passage.
  if (!(l.end - l.start >= 0.1 && l.end <= duration + 1e-9)) Object.assign(l, { start: 0, end: Math.round(duration * 1e6) / 1e6, cycle: true });
  syncRange();
}

// ---------- Takes and feedback ----------

function saveLocalTake(c) {
  if (!localReady() || loaded.id !== c.sourceId) return notify('Reselect the file to capture it');
  const measurement = measureRange(loaded.channels, loaded.sampleRate, c.start, c.end);
  saveTake(c, measurement.peak, { measurement, sourceSnapshot: structuredClone(state.sources[c.sourceId]) });
}

function localFindings() {
  if (!current.measurement) return [['Measurement unavailable', 'This take has no stored measurement.', 'Capture the range again.']];
  const prior = state.history.find(h => h.date === current.ref && h.measurement);
  return measurementFeedback(current.measurement, prior);
}

function localMeta(take, prior) {
  const m = take.measurement;
  let meta = label(take.c) + ' · ' + take.c.section + (take.c.section.endsWith(' s') ? '' : ' · ' + secondsRange(take.c));
  if (m) meta += ' · Sample peak ' + dbText(m.peakDb);
  if (m && prior?.measurement && m.peakDb !== null && prior.measurement.peakDb !== null) meta += ' · ' + deltaText(m.peakDb - prior.measurement.peakDb) + ' vs earlier take';
  return meta;
}

function measurementTable(take) {
  const m = take.measurement;
  if (!m) return '';
  const names = m.channelCount === 2 ? ['Left', 'Right'] : m.channelCount === 1 ? ['Mono'] : m.channels.map((_, i) => 'Ch ' + (i + 1));
  const rows = m.channels.map((c, i) => '<tr><th scope="row">' + names[i] + '</th><td>' + dbText(c.peakDb) + '</td><td>' + dbText(c.rmsDb) + '</td><td>' +
    (c.repeatedFullScaleRuns ? c.fullScaleSamples + ' (' + c.repeatedFullScaleRuns + ' repeated)' : c.fullScaleSamples) + '</td></tr>').join('');
  const src = take.sourceSnapshot;
  return '<table class="measures"><caption>Measured samples ' + m.firstSample + ' to ' + m.endSample + ' (end excluded) · ' + m.duration.toFixed(3) + ' s at ' +
    m.sampleRate + ' Hz' + (src ? ' · ' + esc(src.name) + ' · ID ' + esc(src.id.slice(0, 8)) : '') + '</caption>' +
    '<thead><tr><th scope="col">Channel</th><th scope="col">Sample peak</th><th scope="col">RMS</th><th scope="col">At full scale</th></tr></thead><tbody>' + rows + '</tbody></table>';
}

function localGuidance(q) {
  const [, body, step] = findings()[selected] || findings()[0];
  if (/why/i.test(q)) return body + ' ' + step;
  if (/alternative|instead|another/i.test(q)) return 'Measure a shorter range around the loudest moment, or load a revised bounce and capture the same range to compare.';
  return step;
}
