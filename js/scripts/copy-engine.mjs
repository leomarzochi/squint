// Copies the engine build (../dist/engine/engine-*.{js,wasm}) next to the library entry (dist/),
// which is the default wasmBaseUrl (the directory of index.js). Also copies LICENSE and NOTICE.
import { copyFileSync, existsSync, readdirSync, mkdirSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const pkg = resolve(here, '..');
const engineDir = process.env.SE_ENGINE_DIR ?? resolve(pkg, '..', 'dist', 'engine');
const out = join(pkg, 'dist');
if (!existsSync(engineDir)) {
  console.error(`copy-engine: ${engineDir} not found (build the engine first, or set SE_ENGINE_DIR)`);
  process.exit(1);
}
mkdirSync(out, { recursive: true });
const files = readdirSync(engineDir).filter((f) => /^engine-[a-z-]+\.(js|wasm)$/.test(f));
const want = ['simd-mt', 'simd-st', 'scalar-st'];
for (const v of want) {
  for (const ext of ['js', 'wasm']) {
    if (!files.includes(`engine-${v}.${ext}`)) {
      console.error(`copy-engine: missing engine-${v}.${ext} in ${engineDir}`);
      process.exit(1);
    }
  }
}
for (const f of files) copyFileSync(join(engineDir, f), join(out, f));
for (const f of ['LICENSE', 'NOTICE']) {
  const src = resolve(pkg, '..', f);
  if (existsSync(src)) copyFileSync(src, join(pkg, f));
}
console.log(`copy-engine: ${files.length} files from ${engineDir}`);
