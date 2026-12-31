// Shared Vite pieces for demo/ and bench/web/ (both owned by agent B).
import { createReadStream, existsSync, statSync, cpSync, readdirSync } from "node:fs";
import { extname, join, normalize, resolve, sep } from "node:path";
import type { Alias, Plugin } from "vite";

export const REPO_ROOT = resolve(__dirname, "../..");
export const JS_SRC = join(REPO_ROOT, "js/src");
export const ENGINE_DIR = join(REPO_ROOT, "dist/engine");

type Res = { setHeader: (k: string, v: string) => void; statusCode: number; end: (b?: string) => void };
type Req = { url?: string };

// Cross-origin isolation headers so the threaded WASM build (simd-mt) can run.
// WebKit (Safari, and every iOS browser) supports only COEP require-corp: with "credentialless" it is not
// cross-origin isolated, so the scanner falls back to simd-st (seen on the iPhone 17 Pro Max clips).
// SE_WEBKIT_COEP=1 sends require-corp to WebKit user agents so simd-mt can run there (all our subresources are
// same-origin). It is opt-in: in Playwright's WebKit, getUserMedia never settles on an isolated page, and this
// is not yet verified on a real iPhone (status/S.md).
export function coepFor(userAgent: string | undefined, webkitRequireCorp = process.env.SE_WEBKIT_COEP === "1"): string {
  const ua = userAgent ?? "";
  const webkit = (/AppleWebKit/.test(ua) && !/Chrome\/|Chromium\//.test(ua)) || /\b(CriOS|FxiOS|EdgiOS)\//.test(ua);
  return webkit && webkitRequireCorp ? "require-corp" : "credentialless";
}

const crossOriginIsolation = (req: unknown, res: { setHeader: (k: string, v: string) => void }, next: () => void) => {
  const ua = (req as { headers?: Record<string, string | undefined> }).headers?.["user-agent"];
  res.setHeader("Cross-Origin-Embedder-Policy", coepFor(ua));
  res.setHeader("Vary", "User-Agent");
  res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
  next();
};

export const crossOriginPlugin: Plugin = {
  name: "cross-origin-isolation",
  configureServer(server) {
    server.middlewares.use(crossOriginIsolation);
  },
  configurePreviewServer(server) {
    server.middlewares.use(crossOriginIsolation);
  },
};

const MIME: Record<string, string> = {
  ".wasm": "application/wasm", ".js": "text/javascript", ".mjs": "text/javascript", ".json": "application/json",
  ".seclip": "application/octet-stream", ".y4m": "application/octet-stream", ".bin": "application/octet-stream",
};

/** Serve files of `dir` under URL prefix `prefix` (raw, untransformed), with directory listing as JSON at `${prefix}index.json`. */
export function staticDir(name: string, prefix: string, dir: () => string | string[]): Plugin {
  const handler = (req: Req, res: Res, next: () => void) => {
    const url = decodeURIComponent((req.url ?? "").split("?")[0]!);
    if (!url.startsWith(prefix)) return next();
    const d = dir();
    const roots = Array.isArray(d) ? d : [d];
    const rel = url.slice(prefix.length);
    if (rel === "index.json") {
      res.setHeader("Content-Type", "application/json");
      res.statusCode = 200;
      const files = roots.flatMap((r) => (existsSync(r) ? readdirSync(r).filter((f) => !f.startsWith(".")) : []));
      return res.end(JSON.stringify(files));
    }
    const file = roots
      .map((r) => normalize(join(r, rel)))
      .find((f, i) => f.startsWith(normalize(roots[i]!) + sep) && existsSync(f) && statSync(f).isFile());
    if (!file) {
      res.statusCode = 404;
      return res.end(`not found: ${url} (looked in ${roots.join(", ")})`);
    }
    res.setHeader("Content-Type", MIME[extname(file)] ?? "application/octet-stream");
    res.setHeader("Content-Length", String(statSync(file).size));
    res.setHeader("Cache-Control", "no-cache");
    res.statusCode = 200;
    createReadStream(file).pipe(res as unknown as NodeJS.WritableStream);
  };
  return {
    name,
    configureServer(server) {
      server.middlewares.use(handler as never);
    },
    configurePreviewServer(server) {
      server.middlewares.use(handler as never);
    },
  };
}

/** Serve ../dist/engine at /engine/ in dev/preview and copy it into the build output if it exists. */
export function enginePlugin(): Plugin {
  const serve = staticDir("serve-engine", "/engine/", () => ENGINE_DIR);
  let outDir = "dist";
  return {
    ...serve,
    configResolved(c) {
      outDir = resolve(c.root, c.build.outDir);
    },
    closeBundle() {
      if (existsSync(ENGINE_DIR)) cpSync(ENGINE_DIR, join(outDir, "engine"), { recursive: true });
    },
  };
}

/** `@leomarzochi/squint` and `@leomarzochi/squint/<sub>` → js/src (no install/link step needed). */
export const jsAliases: Alias[] = [
  { find: /^@leomarzochi\/squint$/, replacement: join(JS_SRC, "index.ts") },
  { find: /^@leomarzochi\/squint\/(.*)$/, replacement: join(JS_SRC, "$1.ts") },
];
