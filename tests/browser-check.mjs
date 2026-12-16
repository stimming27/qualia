// Browser checks for the Local WAV milestone and the README smoke flow.
// Needs Playwright and Chrome. Serve dist/ on port 5173 (see CLAUDE.md), run
// `node tools/make-fixtures.cjs`, then `node tests/browser-check.mjs`.
// Optional: OLD_STATE=path/to/music-coach-v4.json to load a session saved by an earlier version.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const base = process.env.BASE_URL || 'http://127.0.0.1:5173/';
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const fixture = name => path.join(root, 'fixtures', name);
const shots = process.env.SHOTS_DIR;

const browser = await chromium.launch({ executablePath: process.env.CHROME || undefined, args: ['--autoplay-policy=no-user-gesture-required'] });
const results = [];
async function check(name, fn) {
  try { await fn(); results.push(['PASS', name]); }
  catch (e) { results.push(['FAIL', name, e.message.split('\n')[0]]); }
}
function expect(condition, message) { if (!condition) throw new Error(message); }

async function open(viewport, storage) {
  const context = await browser.newContext({ viewport });
  if (storage) await context.addInitScript(s => { if (!sessionStorage.getItem('seeded')) { localStorage.setItem('music-coach-v4', s); sessionStorage.setItem('seeded', '1'); } }, storage);
  const page = await context.newPage();
  page.errors = [];
  page.on('pageerror', e => page.errors.push(e.message));
  await page.goto(base);
  return page;
}
const take = page => page.evaluate(() => ({ count: state.history.length, current: current.date, m: current.measurement, c: current.c, ref: current.ref }));
async function listen(page) {
  const before = (await take(page)).count;
  await page.click('#listen');
  await page.waitForFunction(n => state.history.length > n, before, { timeout: 20000 });
}
async function load(page, name) {
  await page.setInputFiles('#wavFile', fixture(name));
  await page.waitForFunction(() => !decoding, null, { timeout: 10000 });
}
const db = v => (v === null ? null : Math.round(v * 100) / 100);

// ---- Desktop: local WAV flows
const page = await open({ width: 1440, height: 900 });
await check('Mixing Coach shows the Demo / Local WAV choice', async () => {
  await page.click('.sourceChoice >> text=Local WAV');
  expect(await page.isVisible('#wavFile'), 'file input missing');
  expect(await page.isDisabled('#listen'), 'Listen should wait for a file');
});
await check('One-second tone: −6.02 dBFS sample peak, −9.03 dBFS RMS', async () => {
  await load(page, 'tone-1k-48k.wav');
  await listen(page);
  const t = await take(page);
  expect(t.m.sampleRate === 48000 && t.m.channelCount === 1 && t.m.samples === 48000, 'wrong format ' + JSON.stringify([t.m.sampleRate, t.m.channelCount, t.m.samples]));
  expect(Math.abs(t.m.channels[0].peakDb + 6.02) <= 0.05, 'peak ' + t.m.channels[0].peakDb);
  expect(Math.abs(t.m.channels[0].rmsDb + 9.03) <= 0.05, 'rms ' + t.m.channels[0].rmsDb);
  expect((await page.textContent('.measures')).includes('−6.02 dBFS'), 'table does not show the peak');
  if (shots) await page.screenshot({ path: path.join(shots, 'desktop-tone.png') });
});
await check('Unequal stereo: silent right channel measures differently', async () => {
  await page.uncheck('#asRevision');
  await load(page, 'left-only.wav');
  await listen(page);
  const t = await take(page);
  expect(t.m.channels[0].silent === false && t.m.channels[1].silent === true, JSON.stringify(t.m.channels.map(c => c.peakDb)));
  expect((await page.textContent('#work')).includes('Silent channel'), 'no Silent channel finding');
});
await check('Range: a transient outside the range has no effect; first sample in, end out', async () => {
  await load(page, 'transient-outside.wav');
  await page.fill('#rangeStart', '0.5'); await page.dispatchEvent('#rangeStart', 'change');
  await page.fill('#rangeEnd', '1.5'); await page.dispatchEvent('#rangeEnd', 'change');
  await listen(page);
  const t = await take(page);
  expect(t.m.firstSample === 24000 && t.m.endSample === 72000, 'interval ' + t.m.firstSample + '–' + t.m.endSample);
  expect(Math.abs(t.m.channels[0].peakDb + 12.04) <= 0.05, 'peak ' + t.m.channels[0].peakDb);
});
await check('Silence is shown and reloads as a valid value', async () => {
  await load(page, 'silence-stereo.wav');
  await listen(page);
  const t = await take(page);
  expect(t.m.silent === true && t.m.peakDb === null, 'not silent');
  await page.reload();
  const after = await take(page);
  expect(after.m.silent === true && after.m.peakDb === null && after.current === t.current, 'silence did not persist');
  expect((await page.textContent('#work')).includes('Silent range'), 'Silent range not shown after reload');
  expect(page.errors.length === 0, page.errors.join('; '));
});
await check('Reload keeps measurements and asks to reselect the file for playback', async () => {
  expect((await page.textContent('#settings')).includes('Reselect this file'), 'no reselect prompt');
  expect(await page.isDisabled('#listen'), 'Listen should wait for the file');
});
await check('Revisions: −3 dB bounce lowers peak and RMS by 3 dB; prompt-only change keeps values and the earlier text', async () => {
  await page.check('#asRevision');
  await load(page, 'mix.wav');
  await page.fill('#rangeStart', '0'); await page.dispatchEvent('#rangeStart', 'change');
  await page.fill('#rangeEnd', '2'); await page.dispatchEvent('#rangeEnd', 'change');
  await page.fill('#stylePrompt', 'Keep the lead close');
  await listen(page);
  const a = await take(page);
  await load(page, 'mix-vocal-down.wav');
  expect((await page.textContent('#listen')).includes('Reassess'), 'revision of the same range should offer Reassess');
  await listen(page);
  const b = await take(page);
  expect(b.ref === a.current, 'revision is not linked to the earlier take');
  expect(b.c.sourceId !== a.c.sourceId, 'revision has the same source id');
  for (let i = 0; i < 2; i++) {
    expect(Math.abs(b.m.channels[i].peakDb - a.m.channels[i].peakDb + 3) <= 0.01, 'peak delta ch' + i);
    expect(Math.abs(b.m.channels[i].rmsDb - a.m.channels[i].rmsDb + 3) <= 0.01, 'rms delta ch' + i);
  }
  expect((await page.textContent('#work')).includes('sample peak −3.00 dB'), 'change finding missing');
  await page.fill('#stylePrompt', 'Big wide chorus');
  await listen(page);
  const c = await take(page);
  expect(JSON.stringify(c.m) === JSON.stringify(b.m), 'measurements changed with the prompt');
  const earlier = await page.evaluate(d => state.history.find(h => h.date === d).c.style, b.current);
  expect(earlier === 'Keep the lead close' && c.c.style === 'Big wide chorus', 'prompt snapshots wrong: ' + earlier + ' / ' + c.c.style);
});
await check('Two files with the same name are distinct sources', async () => {
  await page.uncheck('#asRevision');
  await load(page, 'a/song.wav');
  const first = await page.evaluate(() => state.local.sourceId);
  await load(page, 'b/song.wav');
  const second = await page.evaluate(() => state.local.sourceId);
  const names = await page.evaluate(([x, y]) => [state.sources[x].name, state.sources[y].name], [first, second]);
  expect(first !== second && names[0] === names[1], 'same-name files merged');
});
await check('Recovery: invalid file, cancel and a second load during decoding keep the take consistent', async () => {
  const before = await take(page);
  await load(page, 'not-audio.wav');
  expect((await page.textContent('#decodeStatus')).includes('not a WAV'), 'no error message');
  await page.setInputFiles('#wavFile', []);
  const mid = await take(page);
  expect(mid.current === before.current && mid.count === before.count, 'take changed after an invalid file or cancel');
  await page.evaluate(() => { const orig = File.prototype.arrayBuffer; File.prototype.arrayBuffer = function () { return orig.call(this).then(b => new Promise(r => setTimeout(() => r(b), this.name === 'mix.wav' ? 600 : 0))); }; });
  await page.setInputFiles('#wavFile', fixture('mix.wav'));
  await page.setInputFiles('#wavFile', fixture('tone-1k-48k.wav'));
  await page.waitForTimeout(900);
  const selected = await page.evaluate(() => state.sources[state.local.sourceId].name);
  expect(selected === 'tone-1k-48k.wav', 'stale load won: ' + selected);
  const after = await take(page);
  expect(after.current === before.current, 'displayed take changed');
});
await check('Cancelling a capture creates no take', async () => {
  const before = await take(page);
  await page.click('#listen');
  await page.waitForTimeout(200);
  await page.click('#listen');
  await page.waitForTimeout(1200);
  const after = await take(page);
  expect(after.count === before.count, 'a cancelled pass created a take');
});
await check('No page errors in the local flows', async () => expect(page.errors.length === 0, page.errors.join('; ')));

// ---- Demo smoke flow from README
const demo = await open({ width: 1440, height: 900 });
await check('README smoke flow: style, Chorus capture, accept, done, ask, A/B', async () => {
  await demo.fill('#stylePrompt', 'Organic song, large chorus, acoustic guitar.');
  await demo.click('.markers >> text=Chorus');
  await listen(demo);
  await demo.click('.result.focus >> text=Accept');
  await demo.click('.result.focus >> text=Done');
  await demo.click('#quick >> text=Another option');
  expect((await demo.locator('#log .msg').count()) >= 3, 'chat did not answer');
  await demo.click('#ab >> text=B · Preview');
  await demo.click('#ab >> text=A · Original');
  await demo.click('.markers >> text=Verse 1');
  expect((await demo.textContent('#work')).includes('Chorus'), 'previous take not kept while configuring');
  if (shots) await demo.screenshot({ path: path.join(shots, 'desktop-demo.png') });
});
await check('README smoke flow: Lyrics selection, alternatives and undo', async () => {
  await demo.selectOption('#coach', 'Lyrics Coach');
  await demo.evaluate(() => { const e = $('lyrics'), i = e.value.indexOf('pretend'); e.focus(); e.setSelectionRange(i, i + 7); rememberRange(); });
  await demo.click('#work >> text=Suggest alternatives');
  await demo.click('#choice button >> nth=0');
  expect(!(await demo.inputValue('#lyrics')).includes('pretend'), 'replacement not applied');
  await demo.click('text=Undo change');
  expect((await demo.inputValue('#lyrics')).includes('pretend'), 'undo failed');
  expect(demo.errors.length === 0, demo.errors.join('; '));
});

// ---- Session saved by the previous version
if (process.env.OLD_STATE) {
  const old = await open({ width: 1440, height: 900 }, fs.readFileSync(process.env.OLD_STATE, 'utf8'));
  await check('An old demo session still loads and reviews', async () => {
    expect((await old.textContent('#history')).includes('1 capture'), 'old capture missing');
    expect((await old.textContent('#work')).includes('Chorus'), 'old take not shown');
    await old.click('.sourceChoice >> text=Local WAV');
    await old.click('.sourceChoice >> text=Demo');
    expect(old.errors.length === 0, old.errors.join('; '));
  });
}

// ---- Phone width
const phone = await open({ width: 390, height: 844 });
await check('Phone width: Local WAV capture and results', async () => {
  await phone.click('.sourceChoice >> text=Local WAV');
  await load(phone, 'mix.wav');
  await listen(phone);
  const overflow = await phone.evaluate(() => document.documentElement.scrollWidth > window.innerWidth + 1);
  expect(!overflow, 'page scrolls sideways');
  if (shots) {
    await phone.locator('#settings').screenshot({ path: path.join(shots, 'phone-settings.png') });
    await phone.locator('#work').screenshot({ path: path.join(shots, 'phone-work.png') });
  }
  expect(phone.errors.length === 0, phone.errors.join('; '));
});

await browser.close();
for (const r of results) console.log(r.join(' · '));
const failed = results.filter(r => r[0] === 'FAIL').length;
console.log(`${results.length - failed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
