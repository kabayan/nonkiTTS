// Minimal browser API. Keep js/ and assets/ at their distributed relative paths.
// voice: an id in voices.json ('man2', 'female5', 'man2-en', ...). English voices read English text only.
import { createEngine, loadCatalog } from './engine.js';

export async function createSynthesizer({ voice = 'man2' } = {}) {
  const engine = await createEngine(await loadCatalog());
  const index = await engine.load(voice);
  return { synthesize: (text) => engine.run(index, text) };
}
