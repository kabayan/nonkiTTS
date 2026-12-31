/* nonkiTTS v5.1.1 デモの UI 側。入力を wasm に渡して、返ってきた PCM を鳴らすだけ。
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
  kansai: [
    '今日はええ天気やなあ。',
    'この声は、ブラウザの中だけで作ってるんやで。',
    'ほんまにおおきに。',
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
const el = { text: $('text'), textLabel: $('text-label'), voices: $('voices'), dialect: $('dialect'), play: $('play'), songs: $('songs'), singPlay: $('sing-play'), stop: $('stop'), lyrics: $('lyrics'), volume: $('volume'), volumeVal: $('volume-val'), presets: $('presets'), refs: $('refs'), barWrap: $('bar-wrap'),
  bar: $('bar'), status: $('status'), error: $('error'), result: $('result'), rvoice: $('r-voice'),
  route: $('r-route'), ids: $('r-ids'), ms: $('r-ms'), dur: $('r-dur'), xrt: $('r-xrt'), arena: $('r-arena'), msg: $('r-msg') };

const state = { catalog: null, engine: null, cur: null, ctx: null, gain: null, vol: 1.0, src: null, busy: false,
  picked: null, last: null, dialect: 'standard', preset: null, song: null };
const ui = () => document.documentElement.lang;                  /* 画面の言語。初期値は index.html の先頭で決める */
const t = (ja, en) => (ui() === 'en' ? en : ja);
const voiceName = (v) => t(v.label, `${v.id} (${v.icon === 'man' ? 'male' : 'female'})`);
const dialectOf = (v) => (v.userdictKansai ? state.dialect : 'standard');   /* 英語の声には無い */
const spokenName = (v, dialect) => voiceName(v) + (dialect === 'kansai' ? t('・関西弁', ', Kansai dialect') : '');
const errorText = (e) => t(String((e && e.message) || e), String((e && (e.en || e.message)) || e));
/* wasm の表示は日本語だけなので、英語の画面では結果に出うるものを置き換える */
const routeName = (s) => t(s, { '英語': 'English', '辞書': 'Japanese dictionary', '歌': 'Song' }[s] || 'Kana');
const noteText = (s) => t(s, s.replace(/軟リミッタ (\d+) sample/, 'Soft limiter: $1 samples').replace(/int16 に直すと (\d+) sample がクリップする/, '$1 samples clip in int16'));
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
  const mb = (got / 1048576).toFixed(1);
  setStatus(t(`${label.ja} を読み込み中… ${mb} MB`, `Downloading ${label.en}… ${mb} MB`));
}
const getEngine = () => {
  state.engine ??= createEngine(state.catalog, onProgress).catch((e) => { state.engine = null; throw e; });
  return state.engine;
};

function audioContext() {
  if (state.ctx) return state.ctx;
  const AC = window.AudioContext || window.webkitAudioContext;
  if (!AC) throw new Error(t('このブラウザは Web Audio API に対応していません。', 'This browser does not support the Web Audio API.'));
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
  const s = state.src; if (!s) return; state.src = null; el.stop.disabled = true;
  try { s.stop(); } catch (e) { /* もう終わっている */ }
}
function play(ctx, pcm, sr) {
  stopPlaying();
  const buf = ctx.createBuffer(1, pcm.length, sr);
  buf.getChannelData(0).set(pcm);
  const src = ctx.createBufferSource();
  src.buffer = buf; src.connect(state.gain || ctx.destination);
  src.onended = () => { if (state.src === src) { state.src = null; el.stop.disabled = true; } };
  state.src = src; el.stop.disabled = false; src.start();
}
function showResult() {
  const { v, r, dialect } = state.last, dur = r.pcm.length / r.sampleRate;
  el.rvoice.textContent = spokenName(v, dialect);
  el.route.textContent = routeName(r.route);
  el.ids.textContent = r.ids ? `${fmt(r.ids)} ids` : '—';   /* 歌では数えない */
  el.ms.textContent = `${r.ms.toFixed(1)} ms`;
  el.dur.textContent = t(`${dur.toFixed(3)} 秒（${fmt(r.pcm.length)} sample / ${fmt(r.sampleRate)} Hz）`, `${dur.toFixed(3)} s (${fmt(r.pcm.length)} samples / ${fmt(r.sampleRate)} Hz)`);
  el.xrt.textContent = (r.ms / 1000 / dur).toFixed(3);
  el.arena.textContent = `${fmt(r.arenaUsed)} / ${fmt(r.arenaBytes)} B`;
  setMarkedText(el.msg, noteText(r.message));
}
/* この端末での速さ。ページの「生成速度の目安」と比べられるように、毎回出す */
function speedText(r) {
  const dur = r.pcm.length / r.sampleRate, sec = r.ms / 1000;
  if (!(sec > 0)) return '';
  const x = dur / sec, times = x < 10 ? x.toFixed(1) : String(Math.round(x));
  return t(` ${dur.toFixed(1)} 秒の音声を ${sec.toFixed(2)} 秒で生成（再生時間の ${times} 倍の速さ）`, ` ${dur.toFixed(1)} s of audio in ${sec.toFixed(2)} s (${times}x real time)`);
}
const setBusy = (on) => { state.busy = on; el.play.disabled = on; el.singPlay.disabled = on; };
/* 文と歌で共通の流れ。make(engine, v, dialect) が合成の結果を返し、done(v, dialect) が終わりの文を返す */
async function synthesize(make, done) {
  setBusy(true); stopPlaying();
  let ctx = null;
  try { ctx = audioContext(); ctx.resume(); } catch (e) { /* 再生できなくても合成結果は出す */ }
  try {
    const v = state.cur, dialect = dialectOf(v);
    setStatus(t(`${v.label} を準備中…`, `Preparing ${voiceName(v)}…`));
    const engine = await getEngine();
    await engine.load(v.id, dialect);
    setProgress(null); setStatus(t('合成中…', 'Synthesizing…'));
    await new Promise((r) => setTimeout(r, 0));   /* 「合成中…」を描画させる */
    const r = await make(engine, v, dialect);
    setProgress(null);
    state.last = { v, r, dialect };
    showResult();
    el.result.hidden = false;
    if (ctx) { ctx.resume(); play(ctx, r.pcm, r.sampleRate); setStatus(done(v, dialect) + speedText(r)); }
    else setStatus(t('合成はできましたが、このブラウザでは再生できません。', 'Synthesis finished, but this browser cannot play the audio.'));
  } catch (e) {
    showError(errorText(e)); setStatus(''); setProgress(null);
  } finally {
    setBusy(false);
  }
}
async function onPlay() {
  if (state.busy) return;
  const text = el.text.value;
  clearError(); resetResult();
  if (text.length === 0) { showError(t('文が空です。', 'The text is empty.')); return; }
  await synthesize(async (engine, v, dialect) => engine.run(await engine.load(v.id, dialect), text),
    (v, dialect) => t(`${spokenName(v, dialect)} で合成しました。`, `Synthesized with ${spokenName(v, dialect)}.`));
}
async function onSing() {
  if (state.busy) return;
  const song = state.song;
  clearError(); resetResult();
  /* 歌の高さは譜で決まり、話し方では変わらない。dialect は読み込み済みの声を使い回すためだけに渡す */
  await synthesize((engine, v, dialect) => engine.sing(v.id, song.id, dialect),
    (v) => t(`${voiceName(v)} が「${song.title}」を歌います。`, `${voiceName(v)} sings “${song.title}”.`));
}

/* 選んだ声の言語の曲を並べる。言語が変わらなければ選んだ曲を残す */
function showSongs(lang) {
  if (state.song && state.song.lang === lang) return;
  const songs = state.catalog.songs.filter((s) => s.lang === lang);
  const pick = (s) => { state.song = s; el.lyrics.textContent = s.lyrics; el.lyrics.lang = lang; };
  el.songs.replaceChildren(...songs.map((s, i) => {
    const label = document.createElement('label'), r = document.createElement('input');
    r.type = 'radio'; r.name = 'song'; r.value = s.id; r.checked = i === 0;
    r.addEventListener('change', () => { if (r.checked) pick(s); });
    label.lang = lang; label.append(r, ' ' + s.title);
    return label;
  }));
  pick(songs[0]);
}

function showPresets(key) {
  el.presets.replaceChildren(...PRESETS[key].map((s) => {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = s;
    b.addEventListener('click', () => { el.text.value = s; el.text.focus(); });
    return b;
  }));
}

/* 声と話し方を選ぶ。例文の組が変わり、文が空か例文のままなら、その組の例文に替える（自分で書いた文は残す） */
function selectVoice(v) {
  state.cur = v;
  const key = dialectOf(v) === 'kansai' ? 'kansai' : v.lang;
  el.dialect.hidden = !v.userdictKansai;
  if (state.preset !== key) {
    state.preset = key;
    showPresets(key);
    el.text.lang = v.lang;
    if (!el.text.value || Object.values(PRESETS).flat().includes(el.text.value)) el.text.value = PRESETS[key][0];
  }
  showSongs(v.lang);
  showVoiceText();
}

/* 選んだ声に付く文言と参考音声 */
function showVoiceText() {
  const v = state.cur;
  el.textLabel.textContent = v.lang === 'en' ? t('（英文）', ' (English)') : t('（漢字かな交じり文をそのまま）', ' (Japanese)');
  el.refs.replaceChildren();
  for (const [label, f] of [[t('リファレンス音声', 'reference audio'), v.reference], [t('Irodori-TTS の音声', 'Irodori-TTS audio'), v.irodori]]) {
    if (!f) continue;
    const fig = document.createElement('figure');
    const cap = document.createElement('figcaption');
    cap.textContent = `${voiceName(v)}: ${label}` + (f.text ? t(`「${f.text}」`, ` “${f.text}”`) : '');
    const au = document.createElement('audio');
    au.controls = true; au.preload = 'none'; au.src = './' + f.file; au.volume = state.vol;
    fig.append(cap, au);
    el.refs.append(fig);
  }
}

/* 声を自分で選んでいなければ、画面の言語の最初の声にする */
function defaultVoice(voices) {
  let saved = null;
  try { saved = localStorage.getItem('nonki_web5_voice'); } catch (e) {}
  return voices.find((v) => v.id === (state.picked || saved)) || voices.find((v) => v.lang === ui());
}

function showVoices(voices) {
  el.voices.replaceChildren(...[['ja', t('日本語の声', 'Japanese voices')], ['en', t('英語の声', 'English voices')]].map(([lang, title]) => {
    const set = document.createElement('fieldset');
    const legend = document.createElement('legend');
    legend.textContent = title;
    const grid = document.createElement('div');
    grid.className = 'voices';
    for (const v of voices.filter((x) => x.lang === lang)) {
      const label = document.createElement('label');
      const r = document.createElement('input');
      r.type = 'radio'; r.name = 'voice'; r.value = v.id; r.checked = v === state.cur;
      r.addEventListener('change', () => {
        if (!r.checked) return;
        state.picked = v.id;
        try { localStorage.setItem('nonki_web5_voice', v.id); } catch (e) {}
        selectVoice(v);
      });
      label.append(r, voiceIcon(v), t(v.label.replace('・英語', ''), voiceName(v).replace('-en ', ' ')));   /* 言語は見出しに出ている */
      grid.append(label);
    }
    set.append(legend, grid);
    return set;
  }));
}

/* 画面の言語に依る表示を全部書き直す。静的な文は index.html の data-l を CSS が切り替える */
function render() {
  document.title = t('nonkiTTS v5.1.1 — 文を読む・歌う 音声合成デモ', 'nonkiTTS v5.1.1 — text-to-speech and singing demo');
  for (const b of document.querySelectorAll('[data-ui]')) b.setAttribute('aria-pressed', String(b.dataset.ui === ui()));
  const c = state.catalog;
  if (!c) return;
  const mb = (n) => `${(n / 1048576).toFixed(2)} MB`;
  const range = (xs) => { const a = mb(Math.min(...xs)), b = mb(Math.max(...xs)); return a === b ? a : `${a}${t('〜', ' to ')}${b}`; };
  const n = c.voices.length, model = range(c.voices.map((v) => v.model.bytes)), user = range(c.voices.filter((v) => v.userdict).flatMap((v) => [v.userdict.bytes, v.userdictKansai.bytes]));
  const { ja, en } = c.dicts;
  $('model-bytes').textContent = t(`${n} 声 / 1 声 ${model}`, `${n} voices, ${model} each`);
  $('user-bytes').textContent = t(`${user}（日本語の声）`, `${user} (Japanese voices)`);
  $('dict-bytes').textContent = t(`日本語 ${mb(ja.raw_bytes)}（配信 ${mb(ja.bytes)}、${fmt(ja.entries)} 語） / 英語 ${mb(en.raw_bytes)}（配信 ${mb(en.bytes)}）`,
    `Japanese ${mb(ja.raw_bytes)} (download ${mb(ja.bytes)}, ${fmt(ja.entries)} entries) / English ${mb(en.raw_bytes)} (download ${mb(en.bytes)})`);
  selectVoice(defaultVoice(c.voices));
  showVoices(c.voices);
  if (state.last) showResult();
}
function setLanguage(lang) {
  document.documentElement.lang = lang;
  try { localStorage.setItem('nonki_web5_lang', lang); } catch (e) {}
  clearError(); if (!state.busy) setStatus('');
  render();
}

async function setup() {
  el.play.disabled = true; el.singPlay.disabled = true;
  for (const b of document.querySelectorAll('[data-ui]')) b.addEventListener('click', () => setLanguage(b.dataset.ui));
  try { if (localStorage.getItem('nonki_web5_dialect') === 'kansai') state.dialect = 'kansai'; } catch (e) {}
  for (const r of el.dialect.querySelectorAll('input')) {
    r.checked = r.value === state.dialect;
    r.addEventListener('change', () => {
      if (!r.checked) return;
      state.dialect = r.value;
      try { localStorage.setItem('nonki_web5_dialect', r.value); } catch (e) {}
      selectVoice(state.cur);
    });
  }
  render();
  try {
    state.catalog = await loadCatalog();
    render();
    setBusy(false);
  } catch (e) { showError(t('声の一覧を読めませんでした: ', 'Could not load the voice list: ') + errorText(e)); }
  try { const sv = localStorage.getItem('nonki_web5_vol'); if (sv !== null) applyVolume(sv); else applyVolume(100); } catch (e) { applyVolume(100); }
  if (el.volume) el.volume.addEventListener('input', () => applyVolume(el.volume.value));
  el.play.addEventListener('click', onPlay);
  el.singPlay.addEventListener('click', onSing);
  el.stop.addEventListener('click', stopPlaying);
}
setup();
