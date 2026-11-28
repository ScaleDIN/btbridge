// Restart an ESP32-S3 out of its flash mode (ROM download mode) into the installed firmware, from the browser.
//
// After installing, ESP Web Tools resets the chip with the serial RTS line, which on these boards (USB built into
// the chip) lands in flash mode again: hence "unplug and replug". esptool's "--after watchdog-reset" avoids that
// by arming the chip's RTC watchdog with four register writes; this does the same over Web Serial. The browser
// already has permission for the flash-mode port once it was picked in the Install dialog.

export const ROM_PID = 0x1001;
const RTC = 0x60008000;                      // RTC_CNTL base on the ESP32-S3
const WDT_WPROTECT = RTC + 0xB0, WDT_CONFIG0 = RTC + 0x98, WDT_CONFIG1 = RTC + 0x9C, WDT_WKEY = 0x50D83AA1;

function slip(bytes) {
  const out = [0xC0];
  for (const b of bytes) out.push(...(b === 0xC0 ? [0xDB, 0xDC] : b === 0xDB ? [0xDB, 0xDD] : [b]));
  out.push(0xC0);
  return new Uint8Array(out);
}
function packet(cmd, data) {                 // direction 0, command, length, checksum 0, data
  const p = new Uint8Array(8 + data.length), v = new DataView(p.buffer);
  v.setUint8(0, 0); v.setUint8(1, cmd); v.setUint16(2, data.length, true); v.setUint32(4, 0, true);
  p.set(data, 8);
  return slip(p);
}
function u32s(...vals) {
  const d = new Uint8Array(4 * vals.length), v = new DataView(d.buffer);
  vals.forEach((x, i) => v.setUint32(4 * i, x >>> 0, true));
  return d;
}

// Throws Error with .code: "noport" (none picked), "busy" (another window has it open), "nosync" (no answer).
export async function restartFromFlashMode() {
  let port = (await navigator.serial.getPorts()).find(p => p.getInfo().usbProductId === ROM_PID);
  if (!port) {
    try { port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a, usbProductId: ROM_PID }] }); }
    catch (e) { throw Object.assign(new Error("No port picked"), { code: "noport" }); }
  }
  try { await port.open({ baudRate: 115200 }); }
  catch (e) {
    if (e.name !== "InvalidStateError")
      throw Object.assign(new Error("The port is in use: close the installer window first. (" + e.message + ")"), { code: "busy" });
    throw Object.assign(new Error("The port is still open in the installer window: close that window first."), { code: "busy" });
  }
  const writer = port.writable.getWriter(), reader = port.readable.getReader();
  let rx = [];
  const reading = (async () => {
    try { for (;;) { const { value, done } = await reader.read(); if (done) break; rx.push(...value); } } catch (e) {}
  })();
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  const replied = cmd => {                   // a response frame: C0 01 <cmd> ...
    for (let i = 0; i + 2 < rx.length; i++) if (rx[i] === 0xC0 && rx[i + 1] === 0x01 && rx[i + 2] === cmd) return true;
    return false;
  };
  async function command(cmd, data, wait) {
    rx = [];
    await writer.write(packet(cmd, data));
    for (let t = 0; t < wait; t += 20) { if (replied(cmd)) return true; await sleep(20); }
    return false;
  }
  try {
    const sync = new Uint8Array([0x07, 0x07, 0x12, 0x20, ...new Array(32).fill(0x55)]);
    let ok = false;
    for (let i = 0; i < 10 && !ok; i++) ok = await command(0x08, sync, 300);
    if (!ok) throw Object.assign(new Error("The dongle didn't answer in flash mode."), { code: "nosync" });
    await sleep(100);
    await command(0x09, u32s(WDT_WPROTECT, WDT_WKEY, 0xFFFFFFFF, 0), 300);      // unlock
    await command(0x09, u32s(WDT_CONFIG1, 2000, 0xFFFFFFFF, 0), 300);           // timeout
    try {                                                                      // arm: the chip resets, the port goes away
      await command(0x09, u32s(WDT_CONFIG0, (1 << 31) | (5 << 28) | (1 << 8) | 2, 0xFFFFFFFF, 0), 300);
    } catch (e) {}
  } finally {
    try { await reader.cancel(); } catch (e) {}
    await reading;
    try { reader.releaseLock(); writer.releaseLock(); } catch (e) {}
    try { await port.close(); } catch (e) {}
  }
}
