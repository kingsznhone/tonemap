import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { svelte } from "@sveltejs/vite-plugin-svelte";
import tailwindcss from "@tailwindcss/vite";
import { defineConfig } from "vite";

function resolveAppVersion(): string {
  const envVer = process.env.TONEMAP_VERSION?.trim();
  if (envVer) return envVer.replace(/^[vV]/, "");
  try {
    const rootVer = readFileSync(resolve(import.meta.dirname, "..", "VERSION"), "utf-8").trim();
    if (rootVer) return rootVer.replace(/^[vV]/, "");
  } catch {
    // fall through to package.json
  }
  const pkg = JSON.parse(readFileSync(resolve(import.meta.dirname, "package.json"), "utf-8")) as {
    version?: string;
  };
  return (pkg.version ?? "0.1.0").replace(/^[vV]/, "");
}

const appVersion = resolveAppVersion();

export default defineConfig({
  base: "./",
  plugins: [tailwindcss(), svelte()],
  define: {
    __APP_VERSION__: JSON.stringify(appVersion),
  },
  build: {
    target: "es2022",
  },
});
