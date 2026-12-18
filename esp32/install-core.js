// Verify all firmware bytes and target regions before any device write.
export async function loadFirmware(voice, dialect, progress = () => {}) {
  const base = new URL('./', import.meta.url);
  const response = await fetch(new URL('firmware.json', base), { cache: 'no-cache' });
  if (!response.ok) throw new Error('配布情報を取得できませんでした。');
  const manifest = await response.json(), selected = manifest.voices[voice];
  if (!selected || manifest.chip !== 'ESP32-S3' || manifest.flashBytes !== 8388608) throw new Error('配布情報が対応する機種と一致しません。');
  const kansai = dialect === 'kansai' && selected.lang === 'ja';
  const records = kansai ? [...selected.files.slice(0, -1), selected.kansaiUserdict] : selected.files;
  const files = []; let end = 0;
  for (const record of records) {
    const url = new URL(record.file, base);
    if (url.origin !== base.origin) throw new Error('配布ファイルの取得先が不正です。');
    const res = await fetch(url);
    if (!res.ok) throw new Error(record.label + ' を取得できませんでした。');
    const bytes = new Uint8Array(await res.arrayBuffer());
    if (bytes.length !== record.bytes || await sha256(bytes) !== record.sha256) throw new Error(record.label + ' の照合に失敗しました。ページを再読み込みしてください。');
    if (!Number.isSafeInteger(record.address) || record.address < end || record.address % 4096 || record.address + bytes.length > manifest.flashBytes) throw new Error('書き込み領域が不正です。');
    end = record.address + bytes.length;
    files.push({ ...record, bytes });
    progress(files.length, records.length);
  }
  // [書き込み先, 区画の大きさ]。英語の声はユーザー辞書を使わない
  const slots = [[0, 0x8000], [0x8000, 0x1000], [0x10000, 0x1c0000], [0x1d0000, 0x140000], [0x310000, 0x2e0000]];
  if (selected.lang === 'ja') slots.push([0x5f0000, 0x80000]);
  if (files.length !== slots.length || files.some((f, i) => f.address !== slots[i][0])) throw new Error('必要なファイルがそろっていません。');
  if (files.some((f, i) => f.bytes.length > slots[i][1])) throw new Error('配布ファイルが区画に収まりません。');
  return { voice, kansai, label: selected.label + (kansai ? '・関西弁' : ''), lang: selected.lang, version: manifest.version, files, flashBytes: manifest.flashBytes };
}
export async function sha256(bytes) {
  return Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes)), x => x.toString(16).padStart(2, '0')).join('');
}
export function binaryString(bytes) {
  let value = '';
  for (let i = 0; i < bytes.length; i += 8192) value += String.fromCharCode(...bytes.subarray(i, i + 8192));
  return value;
}
