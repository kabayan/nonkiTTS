// Minimal browser API. Keep js/ and assets/ at their distributed relative paths.
export async function createSynthesizer({ voice = 'man2' } = {}) {
  const base = new URL('./', import.meta.url);
  const metadata = await (await fetch(new URL('voices.json', base))).json();
  const selected = metadata.voices.find(v => v.id === voice);
  if (!selected) throw new Error(`Unknown voice: ${voice}`);
  const factory = (await import(new URL('nonki_web5.mjs', base).href)).default;
  const mod = await factory({ locateFile: name => new URL(name, base).href });
  const push = bytes => {
    const ptr = mod._nonki_web5_alloc(bytes.length);
    if (!ptr) throw new Error('WASM memory allocation failed');
    mod.HEAPU8.set(bytes, ptr);
    return ptr;
  };
  const bytes = async file => {
    const response = await fetch(new URL(file, base));
    if (!response.ok) throw new Error(`HTTP ${response.status}: ${file}`);
    return new Uint8Array(await response.arrayBuffer());
  };
  const compressed = await bytes(metadata.dict.file);
  const dict = new Uint8Array(await new Response(
    new Blob([compressed]).stream().pipeThrough(new DecompressionStream('gzip'))).arrayBuffer());
  const fail = rc => { if (rc < 0) throw new Error(mod.UTF8ToString(mod._nonki_web5_message()) || `nonkiTTS: ${rc}`); };
  fail(mod._nonki_web5_init(push(dict), dict.length));
  const model = await bytes(selected.model.file), user = await bytes(selected.userdict.file);
  const index = mod._nonki_web5_add_voice(push(model), model.length, push(user), user.length, selected.gain, selected.f0sd);
  fail(index);
  fail(mod._nonki_web5_select_voice(index));
  const textCapacity = 16384, textPointer = mod._nonki_web5_alloc(textCapacity);
  if (!textPointer) throw new Error('WASM text allocation failed');
  return {
    synthesize(text) {
      const length = mod.lengthBytesUTF8(text);
      if (length >= textCapacity) throw new Error('入力文が長すぎます。');
      mod.stringToUTF8(text, textPointer, textCapacity);
      fail(mod._nonki_web5_synth(textPointer, length));
      const ptr = mod._nonki_web5_pcm() >>> 2, count = mod._nonki_web5_n_samples();
      return { pcm: mod.HEAPF32.slice(ptr, ptr + count), sampleRate: mod._nonki_web5_sample_rate(),
        route: mod.UTF8ToString(mod._nonki_web5_route()) };
    }
  };
}
