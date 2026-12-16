// Hashes one file (or a share of its algorithms) off the main thread. The file is
// read in chunks, so memory use stays the same for a 1 KB file and a 100 GB file.
// The next chunk is read from disk while the current one is being hashed.
const { parentPort } = require('worker_threads');
const { createHasher, createHmacHasher } = require('./hashers');
const fs = require('fs');

const CHUNK = 8 * 1024 * 1024;
let buffers = null;

parentPort.on('message', async ({ path, algorithms, rounds, key }) => {
  let handle;
  try {
    buffers = buffers || [Buffer.allocUnsafe(CHUNK), Buffer.allocUnsafe(CHUNK)];
    handle = await fs.promises.open(path, 'r');
    // All algorithms are fed from a single read of the file
    const hashers = algorithms.map(a => key ? createHmacHasher(a, key) : createHasher(a));
    let unreported = 0;
    let lastReport = Date.now();

    let current = 0;
    let pending = handle.read(buffers[current], 0, CHUNK, null);
    while (true) {
      const { bytesRead } = await pending;
      if (bytesRead === 0) break;
      const chunk = buffers[current].subarray(0, bytesRead);
      current = 1 - current;
      pending = handle.read(buffers[current], 0, CHUNK, null); // reads while we hash
      hashers.forEach(h => h.update(chunk));
      unreported += bytesRead;
      if (Date.now() - lastReport > 200) {
        parentPort.postMessage({ bytes: unreported });
        unreported = 0;
        lastReport = Date.now();
      }
    }

    const hashes = {};
    algorithms.forEach((algorithm, i) => {
      let hex = hashers[i].digest();
      // Extra rounds re-hash the hex text (same rule as backend.hashText)
      for (let r = 1; r < rounds; r++) {
        hex = createHasher(algorithm).update(hex).digest();
      }
      hashes[algorithm] = hex;
    });

    parentPort.postMessage({ bytes: unreported, done: true, hashes });
  } catch (err) {
    parentPort.postMessage({ done: true, error: err.message });
  } finally {
    if (handle) await handle.close().catch(() => {});
  }
});
