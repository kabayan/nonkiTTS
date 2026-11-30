const SERVICE = 'b7a60000-8e0d-4d87-a3b5-50ad1562c12f';
const uuid = n => 'b7a6000' + n + '-8e0d-4d87-a3b5-50ad1562c12f';
const $ = id => document.getElementById(id);
const supported = !!navigator.bluetooth && window.isSecureContext;
let device = null, say = null, volume = null, state = null, connecting = false, usb = false, speaking = false, epoch = 0;
const connected = () => !!device?.gatt.connected && !!say;
const textBytes = () => new TextEncoder().encode($('ble-text').value);
function update() {
  $('ble-connect').disabled = !supported || connecting || connected() || usb;
  $('ble-disconnect').disabled = !device;
  $('ble-volume').disabled = !connected() || usb;
  const bytes = textBytes();
  $('ble-count').textContent = bytes.length + ' / 126 バイト';
  $('ble-say').disabled = !connected() || usb || speaking || !bytes.length || bytes.length > 126 || $('ble-text').value.includes('\0');
}
function showVolume(value) {
  const percent = Math.round(value / 255 * 100);
  $('ble-volume').value = percent; $('ble-volume-label').textContent = percent + '%';
}
function showState(value) {
  const name = new TextDecoder().decode(value);
  const labels = { ready: '発話できます。', queued: '端末の処理待ちです。', speaking: '端末で発話中…', done: '端末の処理が完了しました。', error: '端末で処理に失敗しました。' };
  speaking = name === 'speaking' || name === 'queued';
  $('ble-result').textContent = labels[name] || name; update();
}
function reset() {
  ++epoch; say = null; volume = null; state = null; device = null; connecting = false; speaking = false;
  $('ble-status').textContent = '未接続'; window.dispatchEvent(new CustomEvent('nonki-bluetooth', { detail: false })); update();
}
$('ble-connect').onclick = async () => {
  const token = ++epoch; connecting = true; let chosen;
  window.dispatchEvent(new CustomEvent('nonki-bluetooth', { detail: true })); update();
  try {
    chosen = await navigator.bluetooth.requestDevice({ filters: [{ services: [SERVICE] }] });
    if (token !== epoch) return;
    device = chosen; update();
    chosen.addEventListener('gattserverdisconnected', () => { if (device === chosen) reset(); }, { once: true });
    const server = await chosen.gatt.connect();
    const service = await server.getPrimaryService(SERVICE);
    const chars = await Promise.all([1, 2, 3].map(n => service.getCharacteristic(uuid(n))));
    if (token !== epoch) { chosen.gatt.disconnect(); return; }
    [say, state, volume] = chars;
    state.addEventListener('characteristicvaluechanged', e => showState(e.target.value));
    volume.addEventListener('characteristicvaluechanged', e => showVolume(e.target.value.getUint8(0)));
    await state.startNotifications(); await volume.startNotifications();
    showState(await state.readValue()); showVolume((await volume.readValue()).getUint8(0));
    if (token !== epoch) { chosen.gatt.disconnect(); return; }
    $('ble-status').textContent = (chosen.name || 'nonkitts-v5') + ' に接続しました。';
    window.dispatchEvent(new CustomEvent('nonki-bluetooth', { detail: true }));
  } catch (e) {
    if (token === epoch) { reset(); $('ble-result').textContent = '接続できませんでした: ' + e.message; }
    chosen?.gatt.disconnect();
  } finally { if (token === epoch) connecting = false; update(); }
};
$('ble-disconnect').onclick = () => { const old = device; reset(); old?.gatt.disconnect(); };
$('ble-volume').oninput = () => { $('ble-volume-label').textContent = $('ble-volume').value + '%'; };
$('ble-volume').onchange = async () => {
  if (!connected()) return;
  try { await volume.writeValueWithResponse(new Uint8Array([Math.round(Number($('ble-volume').value) / 100 * 255)])); }
  catch (e) { $('ble-result').textContent = '音量を変更できませんでした: ' + e.message; }
};
$('ble-text').oninput = update;
$('ble-say').onclick = async () => {
  if (!connected() || $('ble-say').disabled) return;
  const bytes = textBytes(); speaking = true; update();
  try { await say.writeValueWithResponse(bytes); $('ble-result').textContent = '端末へ発話を送りました。'; }
  catch (e) { speaking = false; $('ble-result').textContent = '送信できませんでした: ' + e.message; update(); }
};
window.addEventListener('nonki-usb', e => { usb = e.detail; update(); });
if (!supported) $('ble-status').textContent = 'Web Bluetooth に対応する PC の Chrome / Edge で開いてください。';
update();
