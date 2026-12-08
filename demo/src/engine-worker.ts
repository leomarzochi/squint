// Demo worker: our engine + both comparators (zxing-wasm, BarcodeDetector).
import * as zxing from "zxing-wasm/reader";
import zxingWasmUrl from "zxing-wasm/reader/zxing_reader.wasm?url";
import { createNativeBackend } from "web-scan-engine/backends/native";
import { createSeWasmBackend } from "web-scan-engine/backends/se-wasm";
import { zxingBackendFactory } from "web-scan-engine/backends/zxing";
import { runWorker, type WorkerScope } from "web-scan-engine/worker-runtime";
import { GlLuma } from "../../bench/web/src/gl-luma";

runWorker(self as unknown as WorkerScope, {
  se: createSeWasmBackend,
  zxing: zxingBackendFactory(zxing, { wasmUrl: new URL(zxingWasmUrl, self.location.href).href }),
  native: createNativeBackend,
}, { glLuma: () => GlLuma.create() });
