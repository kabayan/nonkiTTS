// WASM・辞書・声の読み込みと合成。使う言語の辞書と、選んだ声だけを取得する。
const base = new URL('./', import.meta.url);

async function fetchBytes(file, onProgress) {
  const res = await fetch(new URL(file, base));
  if (!res.ok) throw new Error(`${file} を取得できませんでした（HTTP ${res.status}）。`);
  const total = Number(res.headers.get('content-length')) || 0;
  let got = 0;
  let stream = res.body.pipeThrough(new TransformStream({
    transform(chunk, ctrl) { got += chunk.byteLength; onProgress(got, total); ctrl.enqueue(chunk); },
  }));
  if (file.endsWith('.gz')) {
    if (typeof DecompressionStream !== 'function') throw new Error('このブラウザは DecompressionStream に対応していないので、辞書を展開できません。');
    stream = stream.pipeThrough(new DecompressionStream('gzip'));
  }
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

export async function loadCatalog() {
  const res = await fetch(new URL('voices.json', base));
  if (!res.ok) throw new Error(`voices.json を取得できませんでした（HTTP ${res.status}）。`);
  return res.json();
}

export async function createEngine(catalog, onProgress = () => {}) {
  const factory = (await import('./nonki_web5.mjs')).default;
  const mod = await factory({ locateFile: (name) => new URL(name, base).href });
  const str = (p) => (p ? mod.UTF8ToString(p) : '');
  const check = (rc) => { if (rc < 0) throw new Error(str(mod._nonki_web5_message()) || `nonkiTTS: ${rc}`); return rc; };
  const push = (bytes) => {
    const p = mod._nonki_web5_alloc(bytes.length);
    if (!p) throw new Error(`wasm 側で ${bytes.length} B を確保できませんでした（メモリ不足）。`);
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
    const d = await asset(catalog.dicts[lang], lang === 'en' ? '英語の辞書' : '日本語の辞書');
    check(lang === 'en' ? mod._nonki_web5_load_en(d.p, d.n) : mod._nonki_web5_load_dict(d.p, d.n));
  });
  check(mod._nonki_web5_init());
  const textCap = 16384, textPtr = mod._nonki_web5_alloc(textCap);
  if (!textPtr) throw new Error('入力文字列用のバッファを確保できませんでした。');

  const load = (id) => once('voice:' + id, async () => {
    const v = catalog.voices.find((x) => x.id === id);
    if (!v) throw new Error(`Unknown voice: ${id}`);
    await loadDict(v.lang);
    const model = await asset(v.model, `${v.label} の声`);
    const user = v.userdict ? await asset(v.userdict, 'ユーザー辞書') : { p: 0, n: 0 };
    return check(mod._nonki_web5_add_voice(model.p, model.n, user.p, user.n, v.gain, v.f0sd));
  });
  return {
    load,   /* 声の番号を返す。run に渡す */
    run(index, text) {
      const n = mod.lengthBytesUTF8(text);
      if (n >= textCap) throw new Error('入力文が長すぎます。');
      check(mod._nonki_web5_select_voice(index));
      mod.stringToUTF8(text, textPtr, textCap);
      const t0 = performance.now();
      check(mod._nonki_web5_synth(textPtr, n));
      const ms = performance.now() - t0;
      const p = mod._nonki_web5_pcm() >>> 2, count = mod._nonki_web5_n_samples();
      return { pcm: mod.HEAPF32.slice(p, p + count), sampleRate: mod._nonki_web5_sample_rate(), ms,
        route: str(mod._nonki_web5_route()), message: str(mod._nonki_web5_message()), ids: mod._nonki_web5_n_ids(),
        arenaUsed: mod._nonki_web5_arena_used(), arenaBytes: mod._nonki_web5_arena_bytes() };
    },
  };
}
