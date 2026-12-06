import { resolve } from "node:path";
import { defineConfig } from "vitest/config";

const src = (p: string) => resolve(__dirname, "src", p);

// Library build: ESM only, no runtime dependencies. The worker is its own entry (dist/worker.js)
// and is loaded by createScanner() via new URL("./worker.js", import.meta.url).
export default defineConfig({
  build: {
    target: "es2020",
    sourcemap: true,
    emptyOutDir: true,
    lib: {
      formats: ["es"],
      entry: {
        index: src("index.ts"),
        worker: src("worker.ts"),
        "worker-runtime": src("worker-runtime.ts"),
        clip: src("clip.ts"),
        "backends/se-wasm": src("backends/se-wasm.ts"),
        "backends/zxing": src("backends/zxing.ts"),
        "backends/native": src("backends/native.ts"),
      },
    },
    rollupOptions: {
      output: { chunkFileNames: "chunks/[name]-[hash].js" },
    },
  },
  // Tests load ../dist/engine (agent A's build) and ../bench/web/clips.
  server: { fs: { allow: [resolve(__dirname, "..")] } },
  test: {
    environment: "node",
    include: ["test/**/*.test.ts"],
  },
});
