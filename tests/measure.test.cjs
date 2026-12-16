// Run with: node --test tests/
// Fixtures are generated here; no recordings are committed.
const test = require('node:test');
const assert = require('node:assert/strict');
const m = require('../dist/measure.js');

const close = (actual, expected, tolerance = 0.05) =>
  assert.ok(Math.abs(actual - expected) <= tolerance, `expected ${expected} ± ${tolerance}, got ${actual}`);

function sine(rate, seconds, freq, amp) {
  const out = new Float32Array(Math.round(rate * seconds));
  for (let i = 0; i < out.length; i++) out[i] = amp * Math.sin(2 * Math.PI * freq * i / rate);
  return out;
}
const roundTrip = (channels, rate, bits) => m.parseWav(m.encodeWav(channels, rate, bits));

test('one-second 1 kHz sine at 0.5 measures −6.02 dBFS peak and −9.03 dBFS RMS', () => {
  for (const bits of ['float', 24, 16]) {
    const wav = roundTrip([sine(48000, 1, 1000, 0.5)], 48000, bits);
    assert.equal(wav.sampleRate, 48000);
    assert.equal(wav.channels.length, 1);
    const r = m.measureRange(wav.channels, wav.sampleRate, 0, 1);
    assert.equal(r.samples, 48000);
    close(r.channels[0].peakDb, -6.02);
    close(r.channels[0].rmsDb, -9.03);
  }
});

test('silence is reported and survives a JSON round trip', () => {
  const wav = roundTrip([new Float32Array(48000), new Float32Array(48000)], 48000, 16);
  const r = m.measureRange(wav.channels, 48000, 0, 1);
  assert.equal(r.silent, true);
  assert.equal(r.peakDb, null);
  const back = JSON.parse(JSON.stringify(r));
  assert.deepEqual(back, r);
  assert.equal(back.channels[0].rmsDb, null);
  assert.equal(m.measurementFeedback(back)[0][0], 'Silent range');
});

test('unequal stereo gives different channel measurements', () => {
  const wav = roundTrip([sine(44100, 1, 440, 0.5), new Float32Array(44100)], 44100, 24);
  const r = m.measureRange(wav.channels, 44100, 0, 1);
  assert.equal(r.channelCount, 2);
  assert.equal(r.channels[1].silent, true);
  assert.equal(r.channels[0].silent, false);
  assert.ok(m.measurementFeedback(r).some(([title]) => title === 'Silent channel'));
});

test('range includes the first sample and excludes the endpoint', () => {
  const rate = 48000, data = new Float32Array(rate * 2).fill(0.1);
  data[rate - 1] = 0.9;          // just before the range
  data[rate] = 0.3;              // first sample of the range: included
  data[rate + rate / 2] = 0.95;  // the endpoint: excluded
  const r = m.measureRange([data], rate, 1, 1.5);
  assert.equal(r.firstSample, rate);
  assert.equal(r.endSample, rate + rate / 2);
  close(r.channels[0].peak, 0.3, 1e-6);
});

test('a loud transient outside the range has no effect', () => {
  const rate = 48000, quiet = sine(rate, 3, 1000, 0.25), loud = quiet.slice();
  loud[Math.round(rate * 2.5)] = 1;
  const a = m.measureRange([quiet], rate, 0.5, 1.5), b = m.measureRange([loud], rate, 0.5, 1.5);
  assert.deepEqual(a, b);
});

test('lowering the whole signal by 3 dB lowers peak and RMS by 3 dB', () => {
  const rate = 48000, original = sine(rate, 1, 1000, 0.5), gain = Math.pow(10, -3 / 20);
  const lowered = original.map(v => v * gain);
  const a = m.measureRange([original], rate, 0, 1), b = m.measureRange([lowered], rate, 0, 1);
  close(b.channels[0].peakDb - a.channels[0].peakDb, -3, 0.01);
  close(b.channels[0].rmsDb - a.channels[0].rmsDb, -3, 0.01);
  const feedback = m.measurementFeedback(b, { measurement: a });
  const change = feedback.find(([title]) => title === 'Change from the earlier take');
  assert.match(change[1], /sample peak −3\.00 dB/);
});

test('measurements do not depend on anything but samples and range', () => {
  const rate = 48000, data = [sine(rate, 1, 500, 0.4)];
  assert.deepEqual(m.measureRange(data, rate, 0.25, 0.75), m.measureRange(data, rate, 0.25, 0.75));
});

test('repeated full-scale samples are flagged without claiming a cause', () => {
  const rate = 48000, data = sine(rate, 1, 100, 1.4).map(v => Math.max(-1, Math.min(1, v)));
  const r = m.measureRange([data], rate, 0, 1);
  assert.ok(r.channels[0].repeatedFullScaleRuns > 0);
  assert.ok(r.channels[0].longestFullScaleRun >= 2);
  const item = m.measurementFeedback(r).find(([title]) => title === 'Repeated samples at full scale');
  assert.ok(item);
  assert.match(item[1], /does not show the cause/);
});

test('16-bit positive clipping counts as full scale', () => {
  const wav = roundTrip([new Float32Array([1, 1, 1, 0])], 48000, 16);
  const r = m.measureRange(wav.channels, 48000, 0, 4 / 48000);
  assert.equal(r.channels[0].fullScaleSamples, 3);
  assert.equal(r.channels[0].longestFullScaleRun, 3);
});

test('invalid and unsupported files raise readable errors', () => {
  assert.throws(() => m.parseWav(new ArrayBuffer(4)), /not a WAV/);
  assert.throws(() => m.parseWav(new TextEncoder().encode('hello world, not audio').buffer), /not a WAV/);
  const wav = new Uint8Array(m.encodeWav([new Float32Array(10)], 48000, 16));
  new DataView(wav.buffer).setUint16(20, 2, true); // ADPCM
  assert.throws(() => m.parseWav(wav.buffer), /compressed/);
  const empty = new Uint8Array(m.encodeWav([new Float32Array(0)], 48000, 16));
  assert.throws(() => m.parseWav(empty.buffer), /no samples/);
});

test('ranges outside the file are clamped', () => {
  const r = m.measureRange([new Float32Array(100).fill(0.5)], 100, -1, 5);
  assert.equal(r.firstSample, 0);
  assert.equal(r.endSample, 100);
});
