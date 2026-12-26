import { defineConfig } from "@playwright/test";
import path from "node:path";
import { root } from "./tests/closure-root.mjs";

export default defineConfig({
  testDir: "./tests",
  outputDir: path.join(root, "playwright"),
  fullyParallel: false,
  workers: 1,
  timeout: 30000,
  reporter: [["list"], ["json", { outputFile: path.join(root, "results.json") }]],
  use: {
    baseURL: process.env.WVD_NEXT_URL ?? "http://127.0.0.1:17652",
    screenshot: "only-on-failure",
    trace: "retain-on-failure",
  },
  projects: [
    { name: "desktop", use: { viewport: { width: 1440, height: 1000 } } },
    {
      name: "mobile",
      use: { viewport: { width: 390, height: 844 }, isMobile: true },
    },
  ],
});
