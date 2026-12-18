# Integration guide

This guide shows how to use the `@leomarzochi/squint` npm package in Vite, Webpack 5 and Next.js (App Router). The API itself is in [08-public-api.md](08-public-api.md) and the package README is [js/README.md](../js/README.md).

## How the package loads its files

`createScanner()` starts a module Web Worker and the worker loads the engine. Both locations come from the code in `js/src/scanner.ts` and `js/src/backends/se-wasm.ts`:

- The worker is created with `new Worker(workerUrl ?? new URL('worker.js', import.meta.url), { type: 'module' })`. It is a normal URL worker, not a blob worker. You can replace it entirely with the `createWorker` option.
- The engine base URL is `wasmBaseUrl` if given (resolved against `location.href`), otherwise the directory of the package's `index.js` (`new URL('./', import.meta.url)`). A trailing slash is added.
- Inside the worker, `engine-<variant>.js` is loaded with a dynamic `import()` from that base URL, and Emscripten fetches `engine-<variant>.wasm` from the same directory.
- The worker and its chunks import each other by relative path, so the whole `dist/` layout must stay together.

The simplest setup that works in every bundler is to copy `node_modules/@leomarzochi/squint/dist` to a public folder and point the scanner at it:

```ts
const scanner = await createScanner({
  symbologies: ['qr', 'code128'],
  wasmBaseUrl: '/scan/',
  workerUrl: '/scan/worker.js',
});
```

The recommended way to copy depends on the framework, below. Serve `.wasm` as `application/wasm`.

## Vite

The demo in `demo/` is a Vite app and passes `wasmBaseUrl: new URL("engine/", document.baseURI).href`, with the engine files served from an `engine/` folder (the demo uses a small local plugin for that).

For your own app, put the files in `public/`:

```sh
cp -R node_modules/@leomarzochi/squint/dist public/scan
```

```ts
import { createScanner } from '@leomarzochi/squint';
const scanner = await createScanner({
  symbologies: ['qr', 'code128'],
  wasmBaseUrl: '/scan/',
  workerUrl: '/scan/worker.js',
});
```

Vite dev serves `public/` as is, so `.wasm` gets the right type. If you use a non-root `base`, prefix the paths with `import.meta.env.BASE_URL`. Dependency pre-bundling is not needed for the worker path above because the worker is loaded by URL. Not verified: relying on Vite to find and emit the worker and `.wasm` automatically without copying.

## Webpack 5

The package keeps `import.meta.url` and avoids literal asset imports on purpose, so Webpack will not emit the worker or `.wasm` files for you. Copy them:

```sh
npm install --save-dev copy-webpack-plugin
```

```js
// webpack.config.js
const CopyPlugin = require('copy-webpack-plugin');
module.exports = {
  plugins: [
    new CopyPlugin({
      patterns: [{ from: 'node_modules/@leomarzochi/squint/dist', to: 'scan' }],
    }),
  ],
};
```

Then use `wasmBaseUrl: '/scan/'` and `workerUrl: '/scan/worker.js'` as above (adjust for your `publicPath`). Make sure the dev server sends `Content-Type: application/wasm` for `.wasm` (webpack-dev-server does by default). Not verified: a full Webpack 5 build; the setup follows from how the package builds its URLs.

## Next.js (App Router)

The scanner needs `window`, `navigator`, a camera and a Worker, so it must run only on the client. Use a client component and import the package dynamically inside an effect, so nothing runs during server rendering.

1. Copy the files into `public/`, for example in a `postinstall` script:

   ```json
   { "scripts": { "postinstall": "mkdir -p public && cp -R node_modules/@leomarzochi/squint/dist public/scan" } }
   ```

2. Create a client component:

   ```tsx
   // app/scanner.tsx
   'use client';
   import { useEffect, useRef } from 'react';

   export default function Scanner({ onRead }: { onRead: (text: string) => void }) {
     const ref = useRef<HTMLDivElement>(null);
     useEffect(() => {
       let scanner: import('@leomarzochi/squint').Scanner | undefined;
       let cancelled = false;
       (async () => {
         const { createScanner } = await import('@leomarzochi/squint');
         const s = await createScanner({
           symbologies: ['qr', 'code128'],
           wasmBaseUrl: '/scan/',
           workerUrl: '/scan/worker.js',
         });
         if (cancelled) { await s.destroy(); return; }
         scanner = s;
         s.on('result', (r) => onRead(r.text));
         await s.attach(ref.current!);
       })();
       return () => { cancelled = true; void scanner?.destroy(); };
     }, [onRead]);
     return <div ref={ref} style={{ width: '100%', aspectRatio: '4 / 3' }} />;
   }
   ```

3. In a server component page, load it without SSR through a small client wrapper (`next/dynamic` with `ssr: false` is only allowed inside client components in the App Router):

   ```tsx
   // app/scanner-client.tsx
   'use client';
   import dynamic from 'next/dynamic';
   export default dynamic(() => import('./scanner'), { ssr: false });
   ```

`attach()` accepts a container element, which the scanner fills with its own video, or a `<video>` element. Not verified: this snippet was not built against a Next.js project in this repository. In development, React Strict Mode runs effects twice; the `cancelled` flag and `destroy()` above handle that.

## HTTPS and camera access

`getUserMedia` only works in a secure context: HTTPS, or `localhost`. Over plain HTTP on a phone the scanner fails with the `unsupported-browser` error ("navigator.mediaDevices.getUserMedia is unavailable (needs HTTPS)"). The demo uses `@vitejs/plugin-basic-ssl` for local phone testing and serves plain HTTP only when started with `HTTP=1`.

## Choosing a variant, COOP and COEP

`variant` defaults to `'auto'`. The choice in `js/src/caps.ts` is:

- `simd-mt` if the page is cross-origin isolated, `SharedArrayBuffer` exists, the browser has WASM SIMD and `hardwareConcurrency` is at least 4.
- Otherwise `simd-st` if SIMD is available. This is the normal result without extra headers.
- Otherwise `scalar-st`.

A forced `variant: 'simd-mt'` that the page cannot run is downgraded to `simd-st` (or `scalar-st` without SIMD) and the reason is reported in `scanner.info.variantReason`. If the `simd-mt` files are not deployed, the engine loader also falls back to `simd-st`. So you only need the headers if you want the threaded build:

```
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

`Cross-Origin-Embedder-Policy: credentialless` also works in Chromium (the demo's dev server sends it). With either policy, every cross-origin subresource on the page must allow it (CORS or `Cross-Origin-Resource-Policy`), which can break third-party embeds, so enable these headers only if you need `simd-mt`. The `simd-mt` build spawns its own pthread workers from `engine-simd-mt.js`, so it needs the same `worker-src` allowance as the main worker. On iOS, `simd-mt` with `require-corp` is not verified on a real iPhone (see `status/HANDOFF.md`), and the demo's dev server sends `credentialless` to WebKit by default, which WebKit does not treat as isolated, so iOS uses `simd-st` there.

## Content Security Policy

From the code: the worker is a module worker loaded from a URL, and the engine is loaded from URLs with `import()` and `fetch`. No blob or data URLs and no `eval` are used by the package (`blob:` appears in none of `worker.js`, `engine-simd-st.js` or `engine-simd-mt.js` in `dist/`). A policy that works is:

```
script-src 'self' 'wasm-unsafe-eval';
worker-src 'self';
```

- `'wasm-unsafe-eval'` is needed to compile the WebAssembly modules.
- `worker-src 'self'` is enough when the worker and engine files are on your origin. If `wasmBaseUrl` or `workerUrl` point to a CDN, add that origin to `worker-src` and `script-src`, and to `connect-src` for the `.wasm` fetch. A cross-origin module worker also needs CORS headers on the worker file.
- Only if you pass a `createWorker` that builds a blob worker yourself, add `blob:` to `worker-src`.

Not verified in a browser with an enforced CSP: whether `connect-src` is required for the `.wasm` fetch in each browser, and the exact fallback chain from `worker-src` to `child-src` to `script-src` if you omit `worker-src`.

## iOS notes

- Use Safari 16.4 or later (the support table in `docs/01-tech-decisions.md`). iOS uses the `createImageBitmap` frame path or `MediaStreamTrackProcessor` in the worker where available; the fast WebKit path is selected automatically (`scanner.info.frameSource`).
- The scanner sets `playsinline` on its video. If you pass your own `<video>`, set `playsinline` and `muted` yourself.
- Beep only plays after a user gesture. Call `attach()` and `setConfig({ beep: true })` from a tap handler.
- WebKit reports 4 cores on every device with fewer than 8, so the tier choice uses a timing benchmark instead of the core count alone.
- Worker frames are landscape while the iOS video is portrait. The result outline is mapped with `fw` and `fh`; this fix still needs a check on a real phone.
- Cross-origin isolation (`simd-mt`) on iOS is not verified.
