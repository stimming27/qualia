// Writes generated WAV fixtures for browser checks into fixtures/ (ignored by Git).
// Run with: node tools/make-fixtures.cjs
const fs = require('node:fs');
const path = require('node:path');
const { encodeWav } = require('../dist/measure.js');

const out = path.join(__dirname, '..', 'fixtures');
const write = (name, channels, rate, bits = 24) => {
  const file = path.join(out, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, Buffer.from(encodeWav(channels, rate, bits)));
};
const sine = (rate, seconds, freq, amp) => Float32Array.from({ length: Math.round(rate * seconds) }, (_, i) => amp * Math.sin(2 * Math.PI * freq * i / rate));
const gain = (data, db) => data.map(v => v * Math.pow(10, db / 20));

write('tone-1k-48k.wav', [sine(48000, 1, 1000, 0.5)], 48000, 'float');
write('silence-stereo.wav', [new Float32Array(48000), new Float32Array(48000)], 48000, 16);
write('left-only.wav', [sine(44100, 1, 440, 0.5), new Float32Array(44100)], 44100);
const quiet = sine(48000, 3, 1000, 0.25);
quiet[Math.round(48000 * 2.5)] = 0.99;
write('transient-outside.wav', [quiet], 48000, 'float');
const left = sine(48000, 3, 220, 0.4).map((v, i) => v + 0.1 * Math.sin(2 * Math.PI * 1760 * i / 48000));
const right = sine(48000, 3, 330, 0.3);
write('mix.wav', [left, right], 48000, 'float');
write('mix-vocal-down.wav', [gain(left, -3), gain(right, -3)], 48000, 'float');
write('a/song.wav', [sine(48000, 1, 500, 0.5), sine(48000, 1, 500, 0.5)], 48000);
write('b/song.wav', [sine(48000, 1, 500, 0.2), sine(48000, 1, 500, 0.2)], 48000);
fs.writeFileSync(path.join(out, 'not-audio.wav'), 'This is text, not audio.');
console.log('Fixtures written to', out);
