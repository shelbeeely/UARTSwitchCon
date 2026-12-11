const install = document.querySelector('#install');
const status = document.querySelector('#status');
const log = document.querySelector('#log');

async function checkedFetch(path) {
  const response = await fetch(path);
  if (!response.ok) throw new Error(`Could not load ${path} (${response.status})`);
  return response;
}

try {
  const useAndroidUsb = /Android/i.test(navigator.userAgent) || !navigator.serial;
  if (useAndroidUsb && !navigator.usb) throw new Error('Open this page in Android Chrome with USB access.');
  const [{ESPLoader, Transport, WebUSBSerialPort}, manifest] = await Promise.all([
    import('./esptool.js'),
    checkedFetch('./manifest.json').then(response => response.json())
  ]);
  install.disabled = false;
  status.textContent = `Firmware ${manifest.version}. Connect your PiShock to continue.`;
  install.addEventListener('click', async () => {
    install.disabled = true;
    log.textContent = '';
    let transport;
    try {
      const port = useAndroidUsb
        ? (await WebUSBSerialPort.requestPort()).asSerialPort()
        : await navigator.serial.requestPort();
      transport = new Transport(port, false);
      const loader = new ESPLoader({
        transport, baudrate: 115200,
        terminal: {
          clean: () => { log.textContent = ''; },
          writeLine: text => { log.textContent += text + '\n'; },
          write: text => { log.textContent += text; }
        }
      });
      status.textContent = 'Connecting to the bootloader…';
      const chip = await loader.main(document.querySelector('#manual').checked ? 'no_reset' : 'default_reset');
      if (loader.chip.CHIP_NAME !== 'ESP32') throw new Error(`Expected ESP32, detected ${chip}`);
      const files = await Promise.all(manifest.parts.map(async ({path, address}) => {
        const response = await checkedFetch(path);
        return {address, data: new Uint8Array(await response.arrayBuffer())};
      }));
      status.textContent = 'Writing firmware…';
      await loader.writeFlash({
        fileArray: files, flashSize: '4MB', flashMode: 'dio', flashFreq: '40m',
        eraseAll: false, compress: true,
        reportProgress: (index, written, total) => {
          status.textContent = `Installing firmware (${index + 1}/${files.length}) · ${Math.round(written * 100 / total)}%`;
        }
      });
      status.textContent = 'Firmware installed. Press SW1 (EN) to restart.';
    } catch (error) {
      status.textContent = error.message === 'Failed to connect with the device'
        ? 'Could not reach the ESP32. Open Manual boot mode below and try once more.'
        : error.message;
    } finally {
      try { await transport?.disconnect(); } catch { /* Device may already be disconnected. */ }
      install.disabled = false;
    }
  });
} catch (error) {
  status.textContent = error.message;
}
