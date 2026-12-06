import { resolve } from "node:path";
import basicSsl from "@vitejs/plugin-basic-ssl";
import { defineConfig } from "vite";
import { crossOriginPlugin, enginePlugin, jsAliases, REPO_ROOT } from "../bench/web/vite-shared";

// HTTPS by default (camera on phones needs a secure context). HTTP=1 for plain localhost.
export default defineConfig({
  base: "./",
  resolve: { alias: jsAliases },
  server: { port: 8890, host: true, fs: { allow: [REPO_ROOT] } },
  preview: { port: 8890, host: true },
  worker: { format: "es" },
  build: { target: "es2022" },
  plugins: [crossOriginPlugin, enginePlugin(), ...(process.env.HTTP === "1" ? [] : [basicSsl()])],
});
