// Minimal browser API. Keep js/ and assets/ at their distributed relative paths.
// dialect: 'standard' or 'kansai' (Japanese voices only).
// voice: an id in voices.json ('man2', 'female5', 'man2-en', ...). English voices read English text only.
import { createEngine, loadCatalog } from './engine.js';

export async function createSynthesizer({ voice = 'man2', dialect = 'standard' } = {}) {
  const engine = await createEngine(await loadCatalog());
  const index = await engine.load(voice, dialect);
  return { synthesize: (text) => engine.run(index, text) };
}
