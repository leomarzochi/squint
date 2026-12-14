// Gzip size budgets for the published package: JS wrapper (everything in dist/ except the
// engine-*.js glue and .wasm) < 35 KB, each engine-*.wasm <= 470 KB (docs/06).
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join, relative, resolve, dirname } from 'node:path';
import { gzipSync } from 'node:zlib';
import { fileURLToPath } from 'node:url';

const dist = resolve(dirname(fileURLToPath(import.meta.url)), '..', 'dist');
const walk = (d) => readdirSync(d).flatMap((f) => {
  const p = join(d, f);
  return statSync(p).isDirectory() ? walk(p) : [p];
});
const gz = (p) => gzipSync(readFileSync(p), { level: 9 }).length;
let wrapper = 0;
const wasm = [];
for (const p of walk(dist)) {
  const r = relative(dist, p);
  if (r.startsWith('types/') || r.endsWith('.map')) continue;
  if (/^engine-.*\.wasm$/.test(r)) wasm.push([r, gz(p)]);
  else if (r.endsWith('.js') && !/^engine-/.test(r)) wrapper += gz(p);
}
const KB = (n) => (n / 1024).toFixed(1) + ' KB';
let ok = true;
console.log(`JS wrapper (gz -9): ${KB(wrapper)} (budget 35 KB)`);
if (wrapper >= 35 * 1024) ok = false;
for (const [r, n] of wasm) {
  console.log(`${r} (gz -9): ${KB(n)} (budget 470 KB)`);
  if (n > 470 * 1024) ok = false;
}
if (!ok) { console.error('size-check: over budget'); process.exit(1); }
