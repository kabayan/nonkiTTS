/* nonkiTTS v5 デモの UI 側。入力を wasm に渡して、返ってきた PCM を鳴らすだけ。
 * 経路判定（かな / 辞書 / 拒否）も正規化も JS に書かない（決めるのは wasm の nonki_g2p_classify）。
 * 参照は全部相対パス（サイトは /<repo>/ の下に出る）。 */
'use strict';

const PRESETS = [
  'ミリェノヴィッチが企画した、街のどこからでもワイファイを使えるサービスが始まる。',
  '今日は良い天気ですね。',
  '音声合成をマイコンの上で走らせます。',
  '明日の天気は晴れのち曇りでしょう。',
];

const $ = (id) => document.getElementById(id);
// 声のアイコン（インラインの SVG。絵文字はフォントの無い環境で豆腐になるため使わない）
const VOICE_ICONS = {
  man: '<svg class="vicon" viewBox="0 0 32 32" aria-hidden="true"><circle cx="16" cy="16" r="16" fill="#3b82f6"/><circle cx="16" cy="13" r="6" fill="#fff"/><path d="M10 11.5a6 6 0 0 1 12 0c-2-2-4-2.5-6-2.5s-4 .5-6 2.5z" fill="#1e3a8a"/><path d="M6 28a10 8 0 0 1 20 0z" fill="#fff"/></svg>',
  woman: '<svg class="vicon" viewBox="0 0 32 32" aria-hidden="true"><circle cx="16" cy="16" r="16" fill="#ec4899"/><path d="M8.5 21c0-6 1-13 7.5-13s7.5 7 7.5 13z" fill="#831843"/><circle cx="16" cy="13.5" r="5.5" fill="#fff"/><path d="M6 28a10 8 0 0 1 20 0z" fill="#fff"/></svg>',
};
function voiceIcon(v) {
  const span = document.createElement('span');
  span.innerHTML = VOICE_ICONS[v.icon] || '';
  return span.firstChild || document.createTextNode('');
}
const el = { text: $('text'), play: $('play'), volume: $('volume'), volumeVal: $('volume-val'), presets: $('presets'), refs: $('refs'), barWrap: $('bar-wrap'),
  bar: $('bar'), status: $('status'), error: $('error'), result: $('result'), rvoice: $('r-voice'),
  route: $('r-route'), ids: $('r-ids'), ms: $('r-ms'), dur: $('r-dur'), xrt: $('r-xrt'), arena: $('r-arena'), msg: $('r-msg') };

const state = { mod: null, voices: null, cur: null, ctx: null, gain: null, vol: 1.0, src: null, busy: false, textBuf: 0, textCap: 0, loading: null };
const fmt = (n) => n.toLocaleString('en-US');
const setStatus = (s) => { el.status.textContent = s; };

function setMarkedText(node, s) {
  const esc = String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  node.innerHTML = esc.replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>');
}
function showError(s) { setMarkedText(el.error, s); el.error.hidden = false; }
function clearError() { el.error.textContent = ''; el.error.hidden = true; }
function setProgress(f) {
  if (f === null) { el.barWrap.hidden = true; return; }
  el.barWrap.hidden = false; el.bar.style.width = `${Math.max(0, Math.min(1, f)) * 100}%`;
}
function resetResult() {
  for (const k of ['rvoice', 'route', 'ids', 'ms', 'dur', 'xrt', 'arena']) el[k].textContent = '—';
  el.msg.textContent = ''; el.result.hidden = true;
}
const cstr = (mod, p) => (p ? mod.UTF8ToString(p) : '');

async function fetchBytes(url, onProgress) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`${url} を取得できませんでした（HTTP ${res.status}）。`);
  const total = Number(res.headers.get('content-length')) || 0;
  let got = 0;
  let stream = res.body.pipeThrough(new TransformStream({
    transform(chunk, ctrl) { got += chunk.byteLength; onProgress(got, total); ctrl.enqueue(chunk); },
  }));
  if (url.endsWith('.gz')) {
    if (typeof DecompressionStream !== 'function') throw new Error('このブラウザは DecompressionStream に対応していないので、辞書を展開できません。');
    stream = stream.pipeThrough(new DecompressionStream('gzip'));
  }
  return new Uint8Array(await new Response(stream).arrayBuffer());
}
async function fetchLabeled(url, label) {
  setStatus(`${label} を読み込み中…`);
  return fetchBytes(url, (got, total) => {
    if (total > 0) setProgress(got / total); else setProgress(null);
    setStatus(`${label} を読み込み中… ${(got / 1048576).toFixed(1)} MB`);
  });
}
function pushBytes(mod, bytes) {
  const p = mod._nonki_web5_alloc(bytes.length);
  if (!p) throw new Error(`wasm 側で ${fmt(bytes.length)} B を確保できませんでした（メモリ不足）。`);
  mod.HEAPU8.set(bytes, p);   /* HEAPU8 は毎回 Module から読む（メモリ拡張で detach する） */
  return p;
}

/* 初回の合成の前に 1 度だけ: wasm・辞書・2 声をそろえる */
async function ensureReady() {
  if (state.mod) return;
  if (state.loading) return state.loading;
  state.loading = (async () => {
    const meta = await (await fetch('./voices.json')).json();
    const factory = (await import('./nonki_web5.mjs')).default;
    const mod = await factory();
    const dict = await fetchLabeled('./' + meta.dict.file, '辞書');
    let rc = mod._nonki_web5_init(pushBytes(mod, dict), dict.length);
    if (rc < 0) throw new Error(cstr(mod, mod._nonki_web5_message()) || `init が ${rc} を返しました。`);
    const idx = {};
    for (const v of meta.voices) {
      const model = await fetchLabeled('./' + v.model.file, `${v.label} の重み`);
      const user = await fetchLabeled('./' + v.userdict.file, `${v.label} のユーザー辞書`);
      const r = mod._nonki_web5_add_voice(pushBytes(mod, model), model.length, pushBytes(mod, user), user.length, v.gain, v.f0sd);
      if (r < 0) throw new Error(cstr(mod, mod._nonki_web5_message()) || `add_voice が ${r} を返しました。`);
      idx[v.id] = r;
    }
    state.voices = { meta, idx };
    state.mod = mod;
    setProgress(null);
  })();
  try { await state.loading; } finally { state.loading = null; }
}

function audioContext() {
  if (state.ctx) return state.ctx;
  const AC = window.AudioContext || window.webkitAudioContext;
  if (!AC) throw new Error('このブラウザは Web Audio API に対応していません。');
  try { state.ctx = new AC({ sampleRate: 22050 }); } catch (e) { state.ctx = new AC(); }
  state.gain = state.ctx.createGain();
  state.gain.gain.value = state.vol;
  state.gain.connect(state.ctx.destination);
  return state.ctx;
}
function applyVolume(pct) {
  const p = Math.max(0, Math.min(100, Number(pct) || 0));
  state.vol = p / 100;
  if (el.volume) el.volume.value = String(p);
  if (el.volumeVal) el.volumeVal.textContent = `${p}%`;
  if (state.gain) state.gain.gain.value = state.vol;
  if (el.refs) { for (const au of el.refs.querySelectorAll('audio')) au.volume = state.vol; }
  try { localStorage.setItem('nonki_web5_vol', String(p)); } catch (e) {}
}
function stopPlaying() {
  const s = state.src; if (!s) return; state.src = null;
  try { s.stop(); } catch (e) { /* もう終わっている */ }
}
function play(ctx, pcm, sr) {
  stopPlaying();
  const buf = ctx.createBuffer(1, pcm.length, sr);
  buf.getChannelData(0).set(pcm);
  const src = ctx.createBufferSource();
  src.buffer = buf; src.connect(state.gain || ctx.destination);
  src.onended = () => { if (state.src === src) state.src = null; };
  state.src = src; src.start();
}
function writeText(mod, text) {
  const need = mod.lengthBytesUTF8(text);
  if (!state.textBuf || state.textCap < need + 1) {
    state.textCap = Math.max(4096, need + 1);
    state.textBuf = mod._nonki_web5_alloc(state.textCap);
    if (!state.textBuf) throw new Error('入力文字列用のバッファを確保できませんでした。');
  }
  mod.stringToUTF8(text, state.textBuf, state.textCap);
  return { ptr: state.textBuf, len: need };
}

async function onPlay() {
  if (state.busy) return;
  const text = el.text.value;
  clearError(); resetResult();
  if (text.length === 0) { showError('文が空です。'); return; }
  state.busy = true; el.play.disabled = true;
  let ctx = null;
  try { ctx = audioContext(); ctx.resume(); } catch (e) { /* 再生できなくても合成結果は出す */ }
  try {
    await ensureReady();
    const mod = state.mod;
    const vid = state.cur;
    const sel = mod._nonki_web5_select_voice(state.voices.idx[vid]);
    if (sel < 0) throw new Error(cstr(mod, mod._nonki_web5_message()));
    setStatus('合成中…');
    await new Promise((r) => setTimeout(r, 0));   /* 「合成中…」を描画させる */
    const { ptr, len } = writeText(mod, text);
    const t0 = performance.now();
    const rc = mod._nonki_web5_synth(ptr, len);
    const ms = performance.now() - t0;
    const route = cstr(mod, mod._nonki_web5_route());
    const msg = cstr(mod, mod._nonki_web5_message());
    const label = state.voices.meta.voices.find((v) => v.id === vid).label;
    if (rc < 0) {
      el.rvoice.textContent = label; el.route.textContent = route || '—'; el.result.hidden = false;
      showError(msg || `synth が ${rc} を返しました。`); setStatus(''); return;
    }
    const n = mod._nonki_web5_n_samples();
    const sr = mod._nonki_web5_sample_rate();
    const p = mod._nonki_web5_pcm();
    const pcm = mod.HEAPF32.slice(p >> 2, (p >> 2) + n);
    const dur = n / sr;
    el.rvoice.textContent = label;
    el.route.textContent = route;
    el.ids.textContent = `${fmt(mod._nonki_web5_n_ids())} ids`;
    el.ms.textContent = `${ms.toFixed(1)} ms`;
    el.dur.textContent = `${dur.toFixed(3)} 秒（${fmt(n)} sample / ${fmt(sr)} Hz）`;
    el.xrt.textContent = (ms / 1000 / dur).toFixed(3);
    el.arena.textContent = `${fmt(mod._nonki_web5_arena_used())} / ${fmt(mod._nonki_web5_arena_bytes())} B`;
    setMarkedText(el.msg, msg);
    el.result.hidden = false;
    if (ctx) { ctx.resume(); play(ctx, pcm, sr); setStatus(`${label} で合成しました。`); }
    else setStatus('合成はできましたが、このブラウザでは再生できません。');
  } catch (e) {
    showError(String((e && e.message) || e)); setStatus(''); setProgress(null);
  } finally {
    state.busy = false; el.play.disabled = false;
  }
}

async function setup() {
  for (const s of PRESETS) {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = s;
    b.addEventListener('click', () => { el.text.value = s; el.text.focus(); });
    el.presets.appendChild(b);
  }
  el.text.value = PRESETS[0];
  try {
    const meta = await (await fetch('./voices.json')).json();
    $('model-bytes').textContent = meta.voices.map(v => `${v.label}: ${fmt(v.model.bytes)} B`).join(' / ');
    $('user-bytes').textContent = meta.voices.map(v => `${v.label}: ${fmt(v.userdict.bytes)} B`).join(' / ');
    $('dict-bytes').textContent = `${fmt(meta.dict.raw_bytes)} B / 配信 ${fmt(meta.dict.bytes)} B / ${fmt(meta.dict.entries)} 語`;
    meta.voices.forEach((v, i) => {
      // 声ごとに 1 つのブロック: 見出し（選択のラジオ + アイコン + 名前）の下に参考の音声を並べる
      const fig = document.createElement('figure');
      const head = document.createElement('label');
      head.className = 'who';
      const r = document.createElement('input');
      r.type = 'radio'; r.name = 'voice'; r.value = v.id;
      if (i === 0) { r.checked = true; state.cur = v.id; }
      const mark = () => { for (const f of el.refs.querySelectorAll('figure')) f.classList.toggle('on', f === fig); };
      r.addEventListener('change', () => { if (r.checked) { state.cur = v.id; mark(); } });
      head.append(r, voiceIcon(v), v.label);
      fig.appendChild(head);
      const add = (label, f, note) => {
        const cap = document.createElement('div');
        cap.className = 'cap';
        cap.textContent = label;
        const au = document.createElement('audio');
        au.controls = true; au.preload = 'none'; au.src = './' + f.file; au.volume = state.vol;
        fig.append(cap, au);
        if (note) { const n = document.createElement('div'); n.className = 'txt'; n.textContent = note; fig.appendChild(n); }
      };
      if (v.reference) add('リファレンス音声', v.reference);
      if (v.irodori) add('Irodori-TTS の音声', v.irodori, `「${v.irodori.text}」`);
      el.refs.appendChild(fig);
      if (i === 0) fig.classList.add('on');
    });
  } catch (e) { showError(`voices.json を読めませんでした: ${e.message}`); }
  try { const sv = localStorage.getItem('nonki_web5_vol'); if (sv !== null) applyVolume(sv); else applyVolume(100); } catch (e) { applyVolume(100); }
  if (el.volume) el.volume.addEventListener('input', () => applyVolume(el.volume.value));
  el.play.addEventListener('click', onPlay);
}
setup();
