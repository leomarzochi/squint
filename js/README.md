# squint

A WebAssembly QR Code and Code 128 scanner for the browser, built for hard camera frames (motion blur, glare, low contrast, low light) on low-end phones. Decoding runs in a Web Worker; the main thread only handles the camera and drawing. Licensed under Apache-2.0.

## Install

```sh
npm install @leomarzochi/squint   # not published yet: build from source, see the repository README
```

The package ships ES modules, TypeScript types, the worker and three engine builds:

| file | used when |
|---|---|
| `engine-simd-mt.{js,wasm}` | WASM SIMD + threads (needs a cross-origin-isolated page: COOP/COEP headers) |
| `engine-simd-st.{js,wasm}` | WASM SIMD, single thread (the common case) |
| `engine-scalar-st.{js,wasm}` | browsers without WASM SIMD |

The variant is picked at runtime (`variant: 'auto'`). Each `.wasm` is about 0.27 MB gzipped (259 to 280 KB); the JS wrapper is about 31.5 KB gzipped.

## Usage

```ts
import { createScanner } from '@leomarzochi/squint';

const scanner = await createScanner({
  symbologies: ['qr', 'code128'],
  torch: 'auto',            // 'off' | 'manual' (default) | 'auto'
});

scanner.on('result', (r) => console.log(r.symbology, r.text));
scanner.on('torch', (t) => { /* t.suggested: show a torch button */ });

// a <video> element, or a container element the scanner fills with its own video
await scanner.attach(document.querySelector('#camera')!);
// later
await scanner.destroy();
```

See `docs/08-public-api.md` in the repository for the full API (events, telemetry, errors, options).

## Serving the engine files

Framework setup (Vite, Webpack 5, Next.js), COOP/COEP and CSP are covered in the [integration guide](../docs/10-integration-guide.md).

By default the worker and the engine files are loaded from the directory of the package's `index.js` (`new URL('./', import.meta.url)`). This works out of the box with bundlers that keep `import.meta.url` (Vite, webpack 5, Rollup, esbuild with ESM output) as long as the `.wasm` files are emitted next to the bundle.

If your bundler does not copy them, copy the package's `dist/` directory yourself (the worker imports its chunks and backends by relative path, so keep the layout) and point the scanner at it:

```sh
cp -R node_modules/@leomarzochi/squint/dist public/scan
```

```ts
const scanner = await createScanner({
  symbologies: ['qr', 'code128'],
  wasmBaseUrl: '/scan/',
  workerUrl: '/scan/worker.js',
});
```

The files are also available through the package exports, for example `@leomarzochi/squint/engine-simd-st.wasm`.

### Headers

- `.wasm` files must be served as `application/wasm` (streaming compilation).
- The `simd-mt` variant needs `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`. Without them the scanner falls back to `simd-st`.
- With a Content Security Policy, allow `'wasm-unsafe-eval'` in `script-src` and `worker-src 'self'` (or the origin of `wasmBaseUrl`).

## Camera control

The scanner runs a small control loop on the main thread (about 2 Hz). In low light it raises the exposure compensation first, never at the cost of dropping below 15 fps. When the frame stays dark, is limited by sensor noise, or the frame rate floor is reached, it suggests the torch (`torch` event, `suggested: true`) or, with `torch: 'auto'`, turns it on. A torch that the user switched on is never switched off automatically.

## Other entry points

- `@leomarzochi/squint/worker`, `@leomarzochi/squint/worker-runtime`: the worker, for custom worker setups (`createWorker` option).
- `@leomarzochi/squint/clip`: recorded-clip reader and writer (replay and benchmarking).
- `@leomarzochi/squint/backends/zxing`, `@leomarzochi/squint/backends/native`: comparison backends (zxing-wasm, `BarcodeDetector`).
