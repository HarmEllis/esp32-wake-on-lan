import puppeteer from "puppeteer";

const BASE = "http://localhost:5173/esp32-wake-on-lan/";

async function run() {
  const browser = await puppeteer.launch({
    headless: true,
    args: ["--no-sandbox", "--disable-setuid-sandbox"],
  });

  const page = await browser.newPage();
  await page.setViewport({ width: 390, height: 844 }); // iPhone 14 size

  const results = [];
  const errors = [];

  page.on("console", (msg) => {
    if (msg.type() === "error") errors.push(msg.text());
  });
  page.on("pageerror", (err) => errors.push(err.message));

  // ---- Test 1: Home page loads ----
  console.log("Test 1: Home page loads...");
  await page.goto(BASE, { waitUntil: "networkidle0" });
  const title = await page.title();
  const h2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "Home page loads",
    pass: h2 === "ESP32 Wake-on-LAN",
    detail: `title="${title}", h2="${h2}"`,
  });

  // ---- Test 2: Dashboard step cards exist ----
  console.log("Test 2: Dashboard step cards...");
  const spans = await page.$$eval("span", (els) =>
    els.map((el) => el.textContent.trim())
  );
  const expectedSteps = [
    "1. Flash Firmware",
    "2. Set up WiFi",
    "3. Connect to Device",
  ];
  const allFound = expectedSteps.every((s) => spans.includes(s));
  results.push({
    test: "Dashboard step cards present",
    pass: allFound,
    detail: `expected: [${expectedSteps.join(", ")}]`,
  });

  // ---- Test 3: Navigate to Flash Firmware ----
  console.log("Test 3: Flash Firmware screen...");
  await page.goto(BASE + "flash", { waitUntil: "networkidle0" });
  const flashH2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "Flash Firmware screen loads",
    pass: flashH2 === "Flash Firmware",
    detail: `h2="${flashH2}"`,
  });

  // ---- Test 4: Navigate to WiFi Provisioning ----
  console.log("Test 4: WiFi Provisioning screen...");
  await page.goto(BASE + "provision", { waitUntil: "networkidle0" });
  const provH2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "WiFi Provisioning screen loads",
    pass: provH2 != null,
    detail: `h2="${provH2}"`,
  });

  // ---- Test 5: Navigate to Device Setup ----
  console.log("Test 5: Device Setup screen...");
  await page.goto(BASE + "setup", { waitUntil: "networkidle0" });
  const setupH2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "Device Setup screen loads",
    pass: setupH2 != null,
    detail: `h2="${setupH2}"`,
  });

  // ---- Test 6: Navigate to Targets ----
  console.log("Test 6: Targets screen...");
  await page.goto(BASE + "targets", { waitUntil: "networkidle0" });
  const targetsH2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "Targets screen loads",
    pass: targetsH2 != null,
    detail: `h2="${targetsH2}"`,
  });

  // ---- Test 7: Navigate to Settings ----
  console.log("Test 7: Settings screen...");
  await page.goto(BASE + "settings", { waitUntil: "networkidle0" });
  const settingsH2 = await page.$eval("h2", (el) => el.textContent);
  results.push({
    test: "Settings screen loads",
    pass: settingsH2 != null,
    detail: `h2="${settingsH2}"`,
  });

  // ---- Test 8: PWA manifest ----
  console.log("Test 8: PWA manifest...");
  await page.goto(BASE, { waitUntil: "networkidle0" });
  const manifest = await page.evaluate(async () => {
    const link = document.querySelector('link[rel="manifest"]');
    if (!link) return null;
    const resp = await fetch(link.href);
    return resp.json();
  });
  results.push({
    test: "PWA manifest present",
    pass: manifest !== null && manifest.name === "ESP32 Wake-on-LAN",
    detail: manifest
      ? `name="${manifest.name}", display="${manifest.display}"`
      : "no manifest found",
  });

  // ---- Test 9: Service worker registered ----
  console.log("Test 9: Service worker...");
  const swRegistered = await page.evaluate(async () => {
    if (!("serviceWorker" in navigator)) return "not supported";
    const regs = await navigator.serviceWorker.getRegistrations();
    return regs.length > 0 ? "registered" : "none";
  });
  results.push({
    test: "Service worker",
    pass: swRegistered === "registered",
    detail: `status=${swRegistered}`,
  });

  // ---- Test 10: No console errors ----
  results.push({
    test: "No JS console errors",
    pass: errors.length === 0,
    detail:
      errors.length > 0 ? `errors: ${errors.join("; ")}` : "clean",
  });

  // ---- Test 11: Take screenshot ----
  console.log("Test 11: Screenshot...");
  await page.goto(BASE, { waitUntil: "networkidle0" });
  await page.screenshot({
    path: "/workspaces/espidf-wifi-wake-on-lan/webapp/pwa-screenshot.png",
    fullPage: true,
  });
  results.push({
    test: "Screenshot captured",
    pass: true,
    detail: "pwa-screenshot.png",
  });

  // ---- Report ----
  console.log("\n========== PWA TEST RESULTS ==========\n");
  let passed = 0;
  let failed = 0;
  for (const r of results) {
    const icon = r.pass ? "PASS" : "FAIL";
    console.log(`  [${icon}] ${r.test}`);
    console.log(`         ${r.detail}`);
    if (r.pass) passed++;
    else failed++;
  }
  console.log(`\n  Total: ${passed} passed, ${failed} failed out of ${results.length}\n`);

  await browser.close();
  process.exit(failed > 0 ? 1 : 0);
}

run().catch((err) => {
  console.error("Test runner error:", err);
  process.exit(1);
});
