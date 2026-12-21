// WASM・辞書・声の読み込みと合成。使う言語の辞書と、選んだ声だけを取得する。
const base = new URL('./', import.meta.url);

// message は日本語、en は英語の文（画面の言語で選ぶ）
const fail = (ja, en, code) => Object.assign(new Error(ja), { en, code });

async function fetchBytes(file, onProgress) {
  const res = await fetch(new URL(file, base));
  if (!res.ok) throw fail(`${file} を取得できませんでした（HTTP ${res.status}）。`, `Could not download ${file} (HTTP ${res.status}).`);
  const total = Number(res.headers.get('content-length')) || 0;
  let got = 0;
  let stream = res.body.pipeThrough(new TransformStream({
    transform(chunk, ctrl) { got += chunk.byteLength; onProgress(got, total); ctrl.enqueue(chunk); },
  }));
  if (file.endsWith('.gz')) {
    if (typeof DecompressionStream !== 'function') throw fail('このブラウザは DecompressionStream に対応していないので、辞書を展開できません。', 'This browser does not support DecompressionStream, so the dictionary cannot be unpacked.');
    stream = stream.pipeThrough(new DecompressionStream('gzip'));
  }
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

// 利用者の入力で起きるもの（番号は nonki_web5.c の W5_ERR_*）
const ERRORS_EN = {
  '-7': 'The text is empty.',
  '-8': 'The text is too long. Split it into shorter parts.',
  '-9': 'This voice cannot read the text. English voices read English text only, and Japanese voices read Japanese text.',
  '-10': 'This voice cannot read the text.',
  '-11': 'The Japanese text could not be analyzed.',
  '-15': 'Out of memory.',
  '-19': 'This voice cannot sing the song.',
};

export async function loadCatalog() {
  const res = await fetch(new URL('voices.json', base));
  if (!res.ok) throw fail(`voices.json を取得できませんでした（HTTP ${res.status}）。`, `Could not download voices.json (HTTP ${res.status}).`);
  return res.json();
}

export async function createEngine(catalog, onProgress = () => {}) {
  const factory = (await import('./nonki_web5.mjs')).default;
  const mod = await factory({ locateFile: (name) => new URL(name, base).href });
  const str = (p) => (p ? mod.UTF8ToString(p) : '');
  const check = (rc) => { if (rc < 0) throw fail(str(mod._nonki_web5_message()) || `nonkiTTS: ${rc}`, ERRORS_EN[rc] || `Synthesis failed (nonkiTTS error ${rc}).`, rc); return rc; };
  const push = (bytes) => {
    const p = mod._nonki_web5_alloc(bytes.length);
    if (!p) throw fail(`wasm 側で ${bytes.length} B を確保できませんでした（メモリ不足）。`, 'Out of memory.');
    mod.HEAPU8.set(bytes, p);   /* HEAPU8 は毎回 Module から読む（メモリ拡張で detach する） */
    return { p, n: bytes.length };
  };
  // 同じファイル・同じ声は 1 度だけ読む。失敗したら忘れて、次に選んだとき取り直す
  const jobs = new Map();
  const once = (key, run) => {
    if (!jobs.has(key)) jobs.set(key, run().catch((e) => { jobs.delete(key); throw e; }));
    return jobs.get(key);
  };
  const asset = (record, label) => once(record.file, async () =>
    push(await fetchBytes(record.file, (got, total) => onProgress(label, got, total))));
  const loadDict = (lang) => once('dict:' + lang, async () => {
    const d = await asset(catalog.dicts[lang], lang === 'en' ? { ja: '英語の辞書', en: 'English dictionary' } : { ja: '日本語の辞書', en: 'Japanese dictionary' });
    check(lang === 'en' ? mod._nonki_web5_load_en(d.p, d.n) : mod._nonki_web5_load_dict(d.p, d.n));
  });
  check(mod._nonki_web5_init());
  const textCap = 16384, textPtr = mod._nonki_web5_alloc(textCap);
  if (!textPtr) throw fail('入力文字列用のバッファを確保できませんでした。', 'Out of memory.');

  // dialect: 'standard' | 'kansai'（日本語の声だけ。重みは同じものを使い、ユーザー辞書だけが変わる）
  const load = (id, dialect = 'standard') => once(`voice:${id}:${dialect}`, async () => {
    const v = catalog.voices.find((x) => x.id === id);
    if (!v) throw new Error(`Unknown voice: ${id}`);
    await loadDict(v.lang);
    const model = await asset(v.model, { ja: `${v.label} の声`, en: `voice ${v.id}` });
    const record = dialect === 'kansai' ? v.userdictKansai : v.userdict;
    if (dialect === 'kansai' && !record) throw fail(`${v.label} は関西弁に対応していません。`, `${v.id} does not support the Kansai dialect.`);
    const user = record ? await asset(record, { ja: 'ユーザー辞書', en: 'user dictionary' }) : { p: 0, n: 0 };
    return check(mod._nonki_web5_add_voice(model.p, model.n, user.p, user.n, v.gain, v.f0sd));
  });
  const result = (ms) => {
    const p = mod._nonki_web5_pcm() >>> 2, count = mod._nonki_web5_n_samples();
    return { pcm: mod.HEAPF32.slice(p, p + count), sampleRate: mod._nonki_web5_sample_rate(), ms,
      route: str(mod._nonki_web5_route()), message: str(mod._nonki_web5_message()), ids: mod._nonki_web5_n_ids(),
      arenaUsed: mod._nonki_web5_arena_used(), arenaBytes: mod._nonki_web5_arena_bytes() };
  };
  const loadScore = (id) => once('song:' + id, async () => {
    const song = catalog.songs.find((x) => x.id === id);
    if (!song) throw new Error(`Unknown song: ${id}`);
    return new TextDecoder().decode(await fetchBytes(song.file, (got, total) => onProgress({ ja: song.title, en: song.title }, got, total)));
  });
  return {
    load,   /* 声の番号を返す。run に渡す */
    run(index, text) {
      const n = mod.lengthBytesUTF8(text);
      if (n >= textCap) throw fail('入力文が長すぎます。', ERRORS_EN[-8]);
      check(mod._nonki_web5_select_voice(index));
      mod.stringToUTF8(text, textPtr, textCap);
      const t0 = performance.now();
      check(mod._nonki_web5_synth(textPtr, n));
      return result(performance.now() - t0);
    },
    /* 1 曲を歌う。voiceId・songId は voices.json の id で、言語が同じ組だけ歌える。戻り値の形は run と同じ */
    async sing(voiceId, songId, dialect = 'standard') {
      const score = await loadScore(songId), index = await load(voiceId, dialect);
      const v = catalog.voices.find((x) => x.id === voiceId).sing;
      if (mod.lengthBytesUTF8(score) >= textCap) throw fail('曲が長すぎます。', 'The song is too long.');
      check(mod._nonki_web5_select_voice(index));
      mod.stringToUTF8(score, textPtr, textCap);
      const t0 = performance.now();
      check(mod._nonki_web5_sing(textPtr, v.slope, v.icpt, v.hold, v.key));
      return result(performance.now() - t0);
    },
  };
}
