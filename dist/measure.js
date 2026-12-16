// Measurement of real audio. Pure functions with no DOM, transport or UI access.
// Loaded as a browser script (globals) and as a CommonJS module by the Node tests.

const MEASURE_VERSION = 1;
// A sample counts as "at full scale" when its magnitude reaches the largest
// positive 16-bit value. This also covers 24-bit and float files.
const FULL_SCALE = 1 - Math.pow(2, -15);

function toDb(value) {
  return value > 0 ? 20 * Math.log10(value) : null;
}

// ---------- WAV reading ----------

function wavError(message) {
  const error = new Error(message);
  error.name = 'WavError';
  return error;
}

function readTag(view, at) {
  return String.fromCharCode(view.getUint8(at), view.getUint8(at + 1), view.getUint8(at + 2), view.getUint8(at + 3));
}

// Returns { sampleRate, channels: Float32Array[], bitDepth, format, frames }.
// Supports RIFF WAVE with integer PCM (8, 16, 24, 32 bit) or IEEE float (32, 64 bit),
// including WAVE_FORMAT_EXTENSIBLE. Throws a WavError with a readable message otherwise.
function parseWav(buffer) {
  const bytes = buffer instanceof ArrayBuffer ? buffer : buffer.buffer.slice(buffer.byteOffset, buffer.byteOffset + buffer.byteLength);
  const view = new DataView(bytes);
  if (view.byteLength < 12 || readTag(view, 0) !== 'RIFF' || readTag(view, 8) !== 'WAVE') {
    throw wavError('This file is not a WAV file. Choose a WAV bounce from Logic.');
  }
  let fmt = null, dataAt = -1, dataSize = 0, at = 12;
  while (at + 8 <= view.byteLength) {
    const id = readTag(view, at);
    const size = view.getUint32(at + 4, true);
    const body = at + 8;
    if (id === 'fmt ') {
      if (size < 16) throw wavError('The WAV format header is damaged.');
      let code = view.getUint16(body, true);
      const channelCount = view.getUint16(body + 2, true);
      const sampleRate = view.getUint32(body + 4, true);
      const blockAlign = view.getUint16(body + 12, true);
      const bitDepth = view.getUint16(body + 14, true);
      if (code === 0xfffe && size >= 26) code = view.getUint16(body + 24, true);
      fmt = { code, channelCount, sampleRate, blockAlign, bitDepth };
    } else if (id === 'data') {
      dataAt = body;
      dataSize = Math.min(size, view.byteLength - body);
      if (fmt) break;
    }
    at = body + size + (size % 2);
  }
  if (!fmt) throw wavError('The WAV file has no format header.');
  if (dataAt < 0) throw wavError('The WAV file has no audio data.');
  const { code, channelCount, sampleRate, blockAlign, bitDepth } = fmt;
  const isInt = code === 1, isFloat = code === 3;
  if (!isInt && !isFloat) throw wavError('This WAV uses a compressed format. Bounce as PCM or floating point.');
  if (isInt && ![8, 16, 24, 32].includes(bitDepth)) throw wavError('Unsupported bit depth: ' + bitDepth + '-bit.');
  if (isFloat && ![32, 64].includes(bitDepth)) throw wavError('Unsupported floating-point depth: ' + bitDepth + '-bit.');
  if (!channelCount || !sampleRate) throw wavError('The WAV header reports no channels or no sample rate.');
  const width = bitDepth / 8;
  if (blockAlign !== width * channelCount) throw wavError('The WAV header is inconsistent.');
  const frames = Math.floor(dataSize / blockAlign);
  if (!frames) throw wavError('The WAV file contains no samples.');
  const channels = Array.from({ length: channelCount }, () => new Float32Array(frames));
  for (let f = 0; f < frames; f++) {
    const frameAt = dataAt + f * blockAlign;
    for (let c = 0; c < channelCount; c++) {
      const p = frameAt + c * width;
      let v;
      if (isFloat) v = bitDepth === 32 ? view.getFloat32(p, true) : view.getFloat64(p, true);
      else if (bitDepth === 8) v = (view.getUint8(p) - 128) / 128;
      else if (bitDepth === 16) v = view.getInt16(p, true) / 32768;
      else if (bitDepth === 24) {
        let n = view.getUint8(p) | (view.getUint8(p + 1) << 8) | (view.getUint8(p + 2) << 16);
        if (n & 0x800000) n -= 0x1000000;
        v = n / 8388608;
      } else v = view.getInt32(p, true) / 2147483648;
      channels[c][f] = v;
    }
  }
  return { sampleRate, channels, bitDepth, format: isFloat ? 'float' : 'pcm', frames };
}

// Writes a WAV file. Used for generated test fixtures. bits: 16, 24 or 'float'.
function encodeWav(channels, sampleRate, bits = 'float') {
  const count = channels.length, frames = channels[0].length;
  const isFloat = bits === 'float', width = isFloat ? 4 : bits / 8;
  const blockAlign = width * count, dataSize = frames * blockAlign;
  const out = new ArrayBuffer(44 + dataSize), view = new DataView(out);
  const tag = (at, s) => { for (let i = 0; i < 4; i++) view.setUint8(at + i, s.charCodeAt(i)); };
  tag(0, 'RIFF'); view.setUint32(4, 36 + dataSize, true); tag(8, 'WAVE');
  tag(12, 'fmt '); view.setUint32(16, 16, true); view.setUint16(20, isFloat ? 3 : 1, true);
  view.setUint16(22, count, true); view.setUint32(24, sampleRate, true);
  view.setUint32(28, sampleRate * blockAlign, true); view.setUint16(32, blockAlign, true);
  view.setUint16(34, isFloat ? 32 : bits, true);
  tag(36, 'data'); view.setUint32(40, dataSize, true);
  for (let f = 0; f < frames; f++) {
    for (let c = 0; c < count; c++) {
      const p = 44 + f * blockAlign + c * width;
      const v = channels[c][f];
      if (isFloat) view.setFloat32(p, v, true);
      else if (bits === 16) view.setInt16(p, Math.max(-32768, Math.min(32767, Math.round(v * 32768))), true);
      else {
        let n = Math.max(-8388608, Math.min(8388607, Math.round(v * 8388608)));
        if (n < 0) n += 0x1000000;
        view.setUint8(p, n & 255); view.setUint8(p + 1, (n >> 8) & 255); view.setUint8(p + 2, (n >> 16) & 255);
      }
    }
  }
  return out;
}

// ---------- Measurement ----------

// Converts a time range in seconds to a sample interval [first, end).
// The first sample is included and the endpoint is excluded.
function sampleInterval(start, end, sampleRate, length) {
  const clamp = n => Math.max(0, Math.min(length, n));
  const first = clamp(Math.round(start * sampleRate));
  const last = clamp(Math.round(end * sampleRate));
  return { first, end: Math.max(first, last) };
}

function measureChannel(data, first, end) {
  let peak = 0, sum = 0, fullScale = 0, runs = 0, longestRun = 0, run = 0, previous = NaN;
  for (let i = first; i < end; i++) {
    const v = data[i], a = Math.abs(v);
    if (a > peak) peak = a;
    sum += v * v;
    if (a >= FULL_SCALE) {
      fullScale++;
      run = v === previous && run ? run + 1 : 1;
      if (run === 2) runs++;
      if (run > longestRun) longestRun = run;
    } else run = 0;
    previous = v;
  }
  const n = end - first;
  const rms = n ? Math.sqrt(sum / n) : 0;
  return {
    peak, peakDb: toDb(peak), rms, rmsDb: toDb(rms), silent: peak === 0,
    fullScaleSamples: fullScale, repeatedFullScaleRuns: runs, longestFullScaleRun: longestRun >= 2 ? longestRun : 0
  };
}

// Measures the exact samples of [start, end) seconds in every channel.
// Values are finite numbers or null (for silence), so they survive JSON round trips.
function measureRange(channels, sampleRate, start, end) {
  const length = channels[0].length;
  const { first, end: stop } = sampleInterval(start, end, sampleRate, length);
  const perChannel = channels.map(data => measureChannel(data, first, stop));
  const peak = Math.max(...perChannel.map(c => c.peak));
  return {
    version: MEASURE_VERSION,
    sampleRate,
    firstSample: first,
    endSample: stop,
    samples: stop - first,
    start: first / sampleRate,
    duration: (stop - first) / sampleRate,
    channelCount: channels.length,
    channels: perChannel,
    peak,
    peakDb: toDb(peak),
    silent: perChannel.every(c => c.silent)
  };
}

// ---------- Deterministic feedback ----------

const CHANNEL_NAMES = ['Left', 'Right'];
function channelName(m, i) {
  return m.channelCount === 2 ? CHANNEL_NAMES[i] : m.channelCount === 1 ? 'Mono' : 'Channel ' + (i + 1);
}
function dbText(value) {
  return value === null || value === undefined ? 'silent' : (value > -0.005 && value < 0 ? '−0.00' : value.toFixed(2).replace('-', '−')) + ' dBFS';
}
function deltaText(value) {
  const rounded = Math.abs(value) < 0.005 ? 0 : value;
  return (rounded > 0 ? '+' : rounded < 0 ? '−' : '±') + Math.abs(rounded).toFixed(2) + ' dB';
}
function secondsText(seconds) {
  return seconds.toFixed(3) + ' s';
}

// Returns [title, observation, what to try] items. Measurements alone decide them.
function measurementFeedback(m, prior) {
  const items = [];
  const range = secondsText(m.start) + ' to ' + secondsText(m.start + m.duration);
  if (m.silent) {
    items.push(['Silent range', 'Every sample from ' + range + ' is zero in all channels.', 'Check the range, or confirm that the bounce contains audio here.']);
    return items;
  }
  const loudest = m.channels.reduce((best, c, i) => (c.peak > m.channels[best].peak ? i : best), 0);
  items.push(['Sample peak', 'The highest sample peak is ' + dbText(m.peakDb) + ' on the ' + channelName(m, loudest).toLowerCase() + ' channel. This is sample peak, not true peak.',
    'Inter-sample peaks can be higher than sample peaks. A true-peak measurement is planned for a later version.']);
  const clipped = m.channels.map((c, i) => [c, i]).filter(([c]) => c.repeatedFullScaleRuns > 0);
  if (clipped.length) {
    const detail = clipped.map(([c, i]) => channelName(m, i).toLowerCase() + ': ' + c.repeatedFullScaleRuns + ' run' + (c.repeatedFullScaleRuns === 1 ? '' : 's') + ', longest ' + c.longestFullScaleRun + ' samples').join('; ');
    items.push(['Repeated samples at full scale', 'Equal consecutive samples sit at full scale (' + detail + '). This is worth inspecting; the measurement alone does not show the cause.',
      'Find the loudest moments in this range and check the master meter and any limiter before bouncing again.']);
  } else if (m.channels.some(c => c.fullScaleSamples)) {
    items.push(['Samples at full scale', 'Some samples reach full scale, but none repeat at the same value.', 'Leave some headroom on the master if this is unintended.']);
  }
  const silentChannels = m.channels.map((c, i) => [c, i]).filter(([c]) => c.silent);
  if (silentChannels.length) {
    items.push(['Silent channel', 'The ' + silentChannels.map(([, i]) => channelName(m, i).toLowerCase()).join(' and ') + ' channel is silent while the others carry audio.',
      'Check panning, routing and the bounce channel format.']);
  }
  items.push(['Average level (RMS)', m.channels.map((c, i) => channelName(m, i) + ' RMS ' + dbText(c.rmsDb)).join(', ') + '. RMS is an average of signal level, not perceived loudness.',
    'Loudness in LUFS is planned for a later version. Use RMS here to compare revisions of the same range.']);
  if (m.channelCount === 2 && !silentChannels.length) {
    const diff = m.channels[0].rmsDb - m.channels[1].rmsDb;
    if (Math.abs(diff) >= 1.5) {
      items.push(['Channel level difference', 'The ' + (diff > 0 ? 'left' : 'right') + ' channel is ' + Math.abs(diff).toFixed(2) + ' dB higher in RMS over this range.',
        'Check whether a panned part or a stereo effect causes this, and whether it is intended.']);
    }
  }
  if (prior && prior.measurement && !prior.measurement.silent) {
    const p = prior.measurement;
    const parts = ['sample peak ' + deltaText(m.peakDb - p.peakDb)];
    m.channels.forEach((c, i) => {
      const before = p.channels[i];
      if (before && c.rmsDb !== null && before.rmsDb !== null) parts.push(channelName(m, i).toLowerCase() + ' RMS ' + deltaText(c.rmsDb - before.rmsDb));
    });
    items.unshift(['Change from the earlier take', 'Compared with the earlier take of the same range: ' + parts.join(', ') + '.',
      'Listen to both at matched level before deciding whether the change helped.']);
  }
  return items;
}

if (typeof module !== 'undefined' && module.exports) {
  module.exports = { MEASURE_VERSION, FULL_SCALE, toDb, parseWav, encodeWav, sampleInterval, measureRange, measurementFeedback, dbText, deltaText };
}
