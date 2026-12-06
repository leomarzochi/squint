import { resolve } from "node:path";
import basicSsl from "@vitejs/plugin-basic-ssl";
import { defineConfig } from "vite";
import { crossOriginPlugin, enginePlugin, jsAliases, REPO_ROOT, staticDir } from "./vite-shared";

// CLIPS_DIR: folder served at /clips/ (default bench/web/clips/synthetic). HTTPS=1 for phone testing.
const clipsDir = () => resolve(process.env.CLIPS_DIR ?? resolve(__dirname, "clips/synthetic"));

export default defineConfig({
  base: "./",
  resolve: { alias: jsAliases },
  server: { port: 8891, host: true, fs: { allow: [REPO_ROOT] } },
  preview: { port: 8891, host: true },
  worker: { format: "es" },
  build: {
    target: "es2022",
    rollupOptions: {
      input: {
        index: resolve(__dirname, "index.html"),
        replay: resolve(__dirname, "replay.html"),
      },
    },
  },
  plugins: [
    crossOriginPlugin,
    enginePlugin(),
    staticDir("serve-clips", "/clips/", clipsDir),
    ...(process.env.HTTPS === "1" ? [basicSsl()] : []),
  ],
});
