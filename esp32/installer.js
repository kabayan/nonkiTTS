import { loadFirmware, binaryString } from './install-core.js';
const $ = id => document.getElementById(id);
const supported = !!navigator.serial && window.isSecureContext;
let plan = null, loader = null, transport = null, busy = false, bluetooth = false;
const log = text => { $('log').textContent += String(text) + '\n'; };
const error = e => { $('error').hidden = false; $('error').textContent = e.message || String(e); };
function update() {
  $('prepare').disabled = busy;
  $('connect').disabled = !supported || !!loader || busy || bluetooth;
  $('disconnect').disabled = !transport || busy;
  $('write').disabled = !plan || !loader || busy;
  $('voice').disabled = busy;
  $('dialect').disabled = busy || $('voice').value.endsWith('-en');
}
function changedUSB(active) { window.dispatchEvent(new CustomEvent('nonki-usb', { detail: active })); }
window.addEventListener('nonki-bluetooth', e => { bluetooth = e.detail; update(); });
if (!supported) { $('support').hidden = false; $('support').textContent = '書き込みには PC の Chrome / Edge と HTTPS 接続が必要です。'; }
fetch('./firmware.json').then(r => r.json()).then(m => {
  $('version').textContent = '配布する版: ' + m.version;
  for (const [lang, title] of [['ja', '日本語の声'], ['en', '英語の声']]) {
    const group = document.createElement('optgroup');
    group.label = title;
    for (const [id, v] of Object.entries(m.voices)) if (v.lang === lang) group.append(new Option(v.label, id));
    $('voice').append(group);
  }
  update();
}).catch(error);
$('voice').onchange = $('dialect').onchange = () => {
  plan = null; $('prepared').textContent = '選択を変更しました。ファームウェアを準備してください。'; update();
};
$('prepare').onclick = async () => {
  busy = true; plan = null; $('error').hidden = true; update();
  try {
    plan = await loadFirmware($('voice').value, $('dialect').value,
      (n, total) => { $('prepared').textContent = 'ファイルを取得・照合中: ' + n + ' / ' + total; });
    $('prepared').textContent = plan.label + ' / ' + plan.version + ' — ' + plan.files.length + ' ファイルの照合が完了しました。';
  } catch (e) { error(e); } finally { busy = false; update(); }
};
$('connect').onclick = async () => {
  busy = true; $('error').hidden = true; changedUSB(true); update();
  try {
    const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] });
    const { ESPLoader, Transport } = await import('./vendor/esptool-js.js');
    transport = new Transport(port, true);
    loader = new ESPLoader({ transport, baudrate: 921600, romBaudrate: 115200,
      terminal: { clean() {}, write: log, writeLine: log } });
    $('connection').textContent = '端末へ接続中…';
    await loader.main();
    if (loader.chip.CHIP_NAME !== 'ESP32-S3') throw new Error('対象は ESP32-S3 の AtomS3R です。');
    if (typeof loader.detectFlashSize === 'function' && await loader.detectFlashSize() !== '8MB') throw new Error('8 MB flash の端末を選んでください。');
    $('connection').textContent = 'ESP32-S3 に USB 接続しました。';
    changedUSB(true);
  } catch (e) {
    error(e); loader = null;
    try { await transport?.disconnect(); } catch (_) {}
    transport = null; $('connection').textContent = '未接続'; changedUSB(false);
  } finally { busy = false; update(); }
};
async function disconnect() {
  try { await loader?.after('hard_reset'); } catch (_) {}
  try { await transport?.disconnect(); } catch (_) {}
  loader = null; transport = null; $('connection').textContent = '切断しました。端末が起動したら Bluetooth で接続できます。'; changedUSB(false); update();
}
$('disconnect').onclick = disconnect;
$('write').onclick = () => {
  if (!loader || !plan || busy) return;
  $('confirm-voice').textContent = '書き込む声: ' + plan.label + ' / ' + plan.version;
  $('overwrite-dialog').returnValue = 'cancel';
  $('overwrite-dialog').showModal();
};
$('overwrite-dialog').addEventListener('close', async () => {
  if ($('overwrite-dialog').returnValue !== 'write' || !loader || !plan || busy) return;
  const selected = plan; busy = true; $('error').hidden = true; update();
  $('progress').hidden = false; $('progress').value = 0;
  const md5 = input => typeof input === 'string' ? SparkMD5.hashBinary(input) : SparkMD5.ArrayBuffer.hash(input);
  try {
    const files = selected.files.slice().sort((a, b) => Number(a.address === 0x8000) - Number(b.address === 0x8000) || a.address - b.address);
    for (let index = 0; index < files.length; ++index) {
      const file = files[index];
      $('status').textContent = file.label + ' を書き込み中…';
      await loader.writeFlash({ fileArray: [{ address: file.address, data: binaryString(file.bytes) }],
        flashMode: 'dio', flashFreq: '80m', flashSize: '8MB', compress: true, eraseAll: false,
        calculateMD5Hash: md5, reportProgress: (_, written, total) => {
          $('progress').value = 100 * (index + written / total) / files.length;
        } });
      const skip = file.address === 0 ? 16 : 0;
      const actual = String(await loader.flashMd5sum(file.address + skip, file.bytes.length - skip)).toLowerCase();
      const expected = SparkMD5.ArrayBuffer.hash(file.bytes.slice(skip).buffer);
      if (actual !== expected) throw new Error(file.label + ' の書き込み後の照合に失敗しました。もう一度全体を書き込んでください。');
      log(file.label + ': 書き込み・照合完了');
    }
    $('progress').value = 100;
    $('status').textContent = selected.label + ' の書き込みが完了しました。端末を再起動します。';
    $('ble-text').value = selected.lang === 'en' ? 'Would you like a cup of tea?' : selected.kansai ? '今日はええ天気やなあ。' : '今日は良い天気ですね。';
    $('ble-text').dispatchEvent(new Event('input'));
    await disconnect();
  } catch (e) {
    error(e); $('status').textContent = '書き込みが中断されました。ケーブルと接続を確認し、全体を再実行してください。';
  } finally { busy = false; update(); }
});
navigator.serial?.addEventListener('disconnect', () => {
  loader = null; transport = null; changedUSB(false);
  if ($('overwrite-dialog').open) $('overwrite-dialog').close('cancel');
  $('connection').textContent = 'USB 接続が切れました。'; update();
});
update();
