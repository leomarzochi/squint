// Default library worker: our engine + native BarcodeDetector. (zxing-wasm is registered only by the
// demo/bench workers so it never becomes a runtime dependency of this package.)
import { createNativeBackend } from './backends/native.js';
import { createSeWasmBackend } from './backends/se-wasm.js';
import { runWorker, type WorkerScope } from './worker-runtime.js';

runWorker(self as unknown as WorkerScope, { se: createSeWasmBackend, native: createNativeBackend });
