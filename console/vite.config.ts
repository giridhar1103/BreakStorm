import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

// The C++ server serves one flat directory (web/) that it loads at startup,
// so the build writes flat, prefixed file names there and keeps paths relative.
export default defineConfig({
  plugins: [react()],
  base: "./",
  build: {
    outDir: "../web",
    emptyOutDir: false,
    assetsDir: "",
    rollupOptions: {
      output: {
        entryFileNames: "console-[hash].js",
        chunkFileNames: "console-[hash].js",
        assetFileNames: "console-[hash][extname]",
      },
    },
  },
  server: {
    proxy: { "/v1": "http://127.0.0.1:8040", "/healthz": "http://127.0.0.1:8040" },
  },
});
