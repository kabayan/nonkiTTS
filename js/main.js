/* nonkiTTS v5 デモの UI 側。入力を wasm に渡して、返ってきた PCM を鳴らすだけ。
 * 経路判定（かな / 辞書 / 拒否）も正規化も JS に書かない（決めるのは wasm の nonki_g2p_classify）。
 * 参照は全部相対パス（サイトは /<repo>/ の下に出る）。 */
import { createEngine, loadCatalog } from './engine.js';

const PRESETS = {
  ja: [
    'ミリェノヴィッチが企画した、街のどこからでもワイファイを使えるサービスが始まる。',
    '今日は良い天気ですね。',
    '音声合成をマイコンの上で走らせます。',
    '明日の天気は晴れのち曇りでしょう。',
  ],
  en: [
    'Hello! This voice is made entirely inside your browser.',
    "The weather is lovely today, so let's go for a walk.",
    'Would you like a cup of tea?',
  ],
};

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
const el = { text: $('text'), textLabel: $('text-label'), voices: $('voices'), play: $('play'), volume: $('volume'), volumeVal: $('volume-val'), presets: $('presets'), refs: $('refs'), barWrap: $('bar-wrap'),
  bar: $('bar'), status: $('status'), error: $('error'), result: $('result'), rvoice: $('r-voice'),
  route: $('r-route'), ids: $('r-ids'), ms: $('r-ms'), dur: $('r-dur'), xrt: $('r-xrt'), arena: $('r-arena'), msg: $('r-msg') };

const state = { catalog: null, engine: null, cur: null, ctx: null, gain: null, vol: 1.0, src: null, busy: false };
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

function onProgress(label, got, total) {
  setProgress(total > 0 ? got / total : null);
  setStatus(`${label} を読み込み中… ${(got / 1048576).toFixed(1)} MB`);
}
const getEngine = () => {
  state.engine ??= createEngine(state.catalog, onProgress).catch((e) => { state.engine = null; throw e; });
  return state.engine;
};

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
async function onPlay() {
  if (state.busy) return;
  const text = el.text.value;
  clearError(); resetResult();
  if (text.length === 0) { showError('文が空です。'); return; }
  state.busy = true; el.play.disabled = true;
  let ctx = null;
  try { ctx = audioContext(); ctx.resume(); } catch (e) { /* 再生できなくても合成結果は出す */ }
  try {
    const v = state.cur;
    setStatus(`${v.label} を準備中…`);
    const engine = await getEngine();
    const index = await engine.load(v.id);
    setProgress(null); setStatus('合成中…');
    await new Promise((r) => setTimeout(r, 0));   /* 「合成中…」を描画させる */
    const r = engine.run(index, text);
    const dur = r.pcm.length / r.sampleRate;
    el.rvoice.textContent = v.label;
    el.route.textContent = r.route;
    el.ids.textContent = `${fmt(r.ids)} ids`;
    el.ms.textContent = `${r.ms.toFixed(1)} ms`;
    el.dur.textContent = `${dur.toFixed(3)} 秒（${fmt(r.pcm.length)} sample / ${fmt(r.sampleRate)} Hz）`;
    el.xrt.textContent = (r.ms / 1000 / dur).toFixed(3);
    el.arena.textContent = `${fmt(r.arenaUsed)} / ${fmt(r.arenaBytes)} B`;
    setMarkedText(el.msg, r.message);
    el.result.hidden = false;
    if (ctx) { ctx.resume(); play(ctx, r.pcm, r.sampleRate); setStatus(`${v.label} で合成しました。`); }
    else setStatus('合成はできましたが、このブラウザでは再生できません。');
  } catch (e) {
    showError(String((e && e.message) || e)); setStatus(''); setProgress(null);
  } finally {
    state.busy = false; el.play.disabled = false;
  }
}

function showPresets(lang) {
  el.presets.replaceChildren(...PRESETS[lang].map((s) => {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = s;
    b.addEventListener('click', () => { el.text.value = s; el.text.focus(); });
    return b;
  }));
}

/* 声を選ぶ。言語が変わり、文が空か例文のままなら、その言語の例文に替える（自分で書いた文は残す） */
function selectVoice(v) {
  const changed = !state.cur || state.cur.lang !== v.lang;
  state.cur = v;
  if (changed) {
    showPresets(v.lang);
    el.textLabel.textContent = v.lang === 'en' ? '（英文）' : '（漢字かな交じり文をそのまま）';
    el.text.lang = v.lang;
    if (!el.text.value || Object.values(PRESETS).flat().includes(el.text.value)) el.text.value = PRESETS[v.lang][0];
  }
  el.refs.replaceChildren();
  for (const [label, f] of [['リファレンス音声', v.reference], ['Irodori-TTS の音声', v.irodori]]) {
    if (!f) continue;
    const fig = document.createElement('figure');
    const cap = document.createElement('figcaption');
    cap.textContent = `${v.label}: ${label}` + (f.text ? `「${f.text}」` : '');
    const au = document.createElement('audio');
    au.controls = true; au.preload = 'none'; au.src = './' + f.file; au.volume = state.vol;
    fig.append(cap, au);
    el.refs.append(fig);
  }
  try { localStorage.setItem('nonki_web5_voice', v.id); } catch (e) {}
}

function showVoices(voices) {
  let saved = null;
  try { saved = localStorage.getItem('nonki_web5_voice'); } catch (e) {}
  const first = voices.find((v) => v.id === saved) || voices[0];
  for (const [lang, title] of [['ja', '日本語の声'], ['en', '英語の声']]) {
    const set = document.createElement('fieldset');
    const legend = document.createElement('legend');
    legend.textContent = title;
    const grid = document.createElement('div');
    grid.className = 'voices';
    for (const v of voices.filter((x) => x.lang === lang)) {
      const label = document.createElement('label');
      const r = document.createElement('input');
      r.type = 'radio'; r.name = 'voice'; r.value = v.id; r.checked = v === first;
      r.addEventListener('change', () => { if (r.checked) selectVoice(v); });
      label.append(r, voiceIcon(v), v.label.replace('・英語', ''));   /* 言語は見出しに出ている */
      grid.append(label);
    }
    set.append(legend, grid);
    el.voices.append(set);
  }
  selectVoice(first);
}

async function setup() {
  el.play.disabled = true;
  try {
    const c = state.catalog = await loadCatalog();
    const mb = (n) => `${(n / 1048576).toFixed(2)} MB`;
    const range = (xs) => { const a = mb(Math.min(...xs)), b = mb(Math.max(...xs)); return a === b ? a : `${a}〜${b}`; };
    $('model-bytes').textContent = `${c.voices.length} 声 / 1 声 ${range(c.voices.map((v) => v.model.bytes))}`;
    $('user-bytes').textContent = `${range(c.voices.filter((v) => v.userdict).map((v) => v.userdict.bytes))}（日本語の声）`;
    $('dict-bytes').textContent = `日本語 ${mb(c.dicts.ja.raw_bytes)}（配信 ${mb(c.dicts.ja.bytes)}、${fmt(c.dicts.ja.entries)} 語） / 英語 ${mb(c.dicts.en.raw_bytes)}（配信 ${mb(c.dicts.en.bytes)}）`;
    showVoices(c.voices);
    el.play.disabled = false;
  } catch (e) { showError(`声の一覧を読めませんでした: ${e.message}`); }
  try { const sv = localStorage.getItem('nonki_web5_vol'); if (sv !== null) applyVolume(sv); else applyVolume(100); } catch (e) { applyVolume(100); }
  if (el.volume) el.volume.addEventListener('input', () => applyVolume(el.volume.value));
  el.play.addEventListener('click', onPlay);
}
setup();
