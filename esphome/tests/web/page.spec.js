// Device page (firmware/web/bundle.js) against mock_device.py. Each test
// resets the mock, optionally with state overrides, and checks what the page
// shows and what it posts back to /gameday/set.
const base = require("@playwright/test");
const { expect } = base;

// Answer every off-device request locally so the suite needs no network.
// Uncaught page errors fail the test.
// expand opens every folding card so tests reach controls
const test = base.test.extend({
  expand: [true, { option: true }],
  page: async ({ page, baseURL, expand }, use) => {
    if (expand) await page.addInitScript(() => { try { localStorage.setItem("gd.expand", "1"); } catch (_) {} });
    const errors = [];
    page.on("pageerror", (e) => errors.push(e.message));
    await page.route(
      (url) => url.origin !== new URL(baseURL).origin,
      (route) => route.fulfill({ status: 404, body: "" }),
    );
    await use(page);
    expect(errors, "uncaught errors on the page").toEqual([]);
  },
});

// wifi: the saved network list the mock answers with; undefined keeps the
// mock's default, null is firmware without the list.
const reset = (request, state, fail, wifi) =>
  request.post("/_reset", { data: wifi === undefined ? { state, fail } : { state, fail, wifi } });
const sets = async (request) =>
  (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/set").map((p) => p.q);
const expectSet = (request, q) => expect.poll(() => sets(request)).toContainEqual(q);
const deviceState = async (request) => (await request.get("/gameday/state")).json();
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// A busy panel answers late. Each /gameday/state read is taken when it
// arrives and handed to the page `ms` later, so a read that left before a tap
// comes back with the settings from before it.
const slowReads = (page, ms) =>
  page.route("**/gameday/state*", async (route) => {
    const res = await route.fetch();
    await sleep(ms);
    await route.fulfill({ response: res });
  });
// Holds the first /gameday/set for `ms` before it reaches the mock, so a later
// post sent alongside it would land first.
const slowFirstPost = (page, ms) => {
  let first = true;
  return page.route("**/gameday/set*", async (route) => {
    if (first) { first = false; await sleep(ms); }
    await route.continue();
  });
};
// Checks the texts every 100 ms for `ms`, so a late read that redraws the old
// value fails the test instead of slipping between two checks.
const staysAs = async (locator, texts, ms) => {
  for (const end = Date.now() + ms; Date.now() < end; await sleep(100))
    expect(await locator.allTextContents()).toEqual(texts);
};

test("Diagnostics shows the Wi-Fi history, its drops and the weak-signal hint", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#rssi")).toHaveText("-61 dBm");
  await expect(page.locator("#wifiWeak")).toBeHidden();
  // Up an hour: every drop since start is in the day.
  await expect(page.locator("#wifiDrops")).toHaveText("1 since start");
  await expect(page.locator("#wifiLast")).toHaveText("Last: signal lost, 40 min ago, back in 42 s");
  await expect(page.locator("#wifiSpark .ln")).toHaveCount(1);
  await expect(page.locator("#wifiSpark .gap")).toHaveCount(1);
  await expect(page.locator("#wifiSpark")).toHaveAttribute("aria-label", "Signal over the last 1 h: -64 to -58 dBm");
  await expect(page.locator("#wifiFrom")).toHaveText("1 h ago");

  // A full day, weak for the last stretch, three drops in it of two kinds.
  const hist = Array(288).fill(-66);
  for (let i = 270; i < 288; i++) hist[i] = -80;
  await reset(request, { wifi: {
    rssi: -81, step: 300, hist, weak: true, drops: 5, day: 3, causes: { signal: 2, router: 1, roam: 4 },
    last: "router", last_ago: 7300,
  } });
  await page.reload();
  await expect(page.locator("#wifiWeak")).toBeVisible();
  await expect(page.locator("#wifiWeak")).toHaveText(/Move the panel closer to the router/);
  await expect(page.locator("#wifiDrops")).toHaveText("3 in 24 h");
  await expect(page.locator("#wifiLast")).toHaveText(
    "Last: dropped by the router, 2 h 2 min ago. 2 signal lost, 1 dropped by the router");
  await expect(page.locator("#wifiSpark")).toHaveAttribute("aria-label", /weak for 1 h 30 min$/);
  await expect(page.locator("#wifiFrom")).toHaveText("24 h ago");

  // No drops, and only a few minutes of history: no line yet.
  await reset(request, { wifi: { rssi: -55, step: 300, hist: [-55], weak: false, drops: 0, day: 0, causes: {} } });
  await page.reload();
  await expect(page.locator("#wifiDrops")).toHaveText("None");
  await expect(page.locator("#wifiLast")).toHaveText("");
  await expect(page.locator("#wifiSparkBox")).toBeHidden();

  // Firmware before the history: the rows stay hidden, Signal still comes from the RSSI sensor.
  await reset(request, { wifi: null });
  await page.reload();
  await expect(page.locator("#hostname")).toHaveText("flightpanel-2f6a70.local");
  await expect(page.locator("#wifiDiag")).toBeHidden();
});

test("a failed settings post is retried once, then reported", async ({ page, request }) => {
  await reset(request, {}, ["set"]);
  await page.goto("/");
  await expect(page.locator('.sw[data-set="bootaddr"]')).toHaveClass(/\bon\b/);
  await page.locator('.sw[data-set="bootaddr"]').click();
  await expect(page.locator("#toast")).toHaveText("Device did not respond (HTTP 500). Try again.");
  expect(await sets(request)).toEqual([{ bootaddr: "0" }, { bootaddr: "0" }]);
  // The switch shows what the panel still has.
  await expect(page.locator('.sw[data-set="bootaddr"]')).toHaveClass(/\bon\b/);
});

// A phone, with no ESPHome page script
test.describe("a phone", () => {
  test.use({ viewport: { width: 375, height: 812 }, isMobile: true, hasTouch: true });

  test("the page sets its own phone width, language and title", async ({ page, request }) => {
    await reset(request);
    await page.goto("/");
    await expect(page.locator("#hostname")).toHaveText("flightpanel-2f6a70.local");
    await expect(page.locator('meta[name="viewport"]')).toHaveAttribute("content", "width=device-width, initial-scale=1");
    expect(await page.evaluate(() => [innerWidth, matchMedia("(max-width: 560px)").matches])).toEqual([375, true]);
    expect(await page.evaluate(() => document.documentElement.lang)).toBe("en");
    await expect(page).toHaveTitle("Flight display 2f6a70");
    // The words and the hint beside a switch flip it
    await page.locator("#nightCtls .ctl label").first().click();
    await expectSet(request, { night: "1" });
    await expect(page.getByRole("switch", { name: "Night hours" })).toHaveAttribute("aria-checked", "true");
    await page.locator("#nightCtls .ctl label small").first().click();
    await expectSet(request, { night: "0" });
  });
});

test("the page has an airplane for its icon and nothing from the scoreboard", async ({ page, request }) => {
  await reset(request, { arcade: null });
  await page.goto("/");
  await expect(page.locator("#hostname")).toHaveText("flightpanel-2f6a70.local");
  await expect(page.locator('link[rel="icon"]')).toHaveAttribute("href", /^data:image\/png;base64,/);
  expect(await page.locator("body").innerText()).not.toMatch(/\b(score|scoreboard|team|teams|league|ESPN|game|bets?)\b/i);
});

test("clock size: normal by default, each posts large and back, hidden on older firmware", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#sizeCtls")).toBeVisible();
  const clock = page.getByRole("combobox", { name: "Clock size", exact: true });
  await expect(clock).toHaveAccessibleDescription(/bigger where it fits\.$/);
  await expect(clock).toHaveValue("0");
  await clock.selectOption({ label: "Large" });
  await expectSet(request, { clocksize: "1" });
  await expect(clock).toHaveValue("1");
  await clock.selectOption({ label: "Normal" });
  await expectSet(request, { clocksize: "0" });
  await expect.poll(async () => (await deviceState(request)).clocksize).toBe(0);
  await page.reload();
  await expect(clock).toHaveValue("0");
  // Firmware from before the setting leaves it out.
  await reset(request, { clocksize: null });
  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#sizeCtls")).toBeHidden();
});

test("a screen reader gets each control's name, role and state", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/on/);
  await expect(page.locator("#conn")).toHaveAttribute("aria-live", "polite");
  await expect(page.locator("#toast")).toHaveAttribute("role", "status");

  const boot = page.getByRole("switch", { name: "Show the address when the panel starts" });
  await expect(boot).toBeChecked();
  await boot.click();
  await expectSet(request, { bootaddr: "0" });
  await expect(boot).not.toBeChecked();
  // The entity controls built from the event stream
  await expect(page.getByRole("switch", { name: "Panel on" })).toBeChecked();
  await expect(page.getByRole("slider", { name: "Brightness", exact: true })).toHaveValue("128");
  await expect(page.getByRole("switch", { name: "Night hours" })).not.toBeChecked();
  await expect(page.getByRole("combobox", { name: "Showing" })).toHaveValue("Flights");
  await expect(page.getByRole("button", { name: /^One 128x64 panel/ })).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByRole("button", { name: "One 64x64 panel" })).toHaveAttribute("aria-pressed", "false");
});

test("Showing lists the panel's pages and puts one on it", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const showing = page.getByRole("combobox", { name: "Showing" });
  await expect(showing.locator("option")).toHaveText(["Flights", "Clock"]);
  const put = page.waitForRequest((r) => r.method() === "POST" && r.url().endsWith("/select/Select%20Page/set?option=Clock"));
  await showing.selectOption("Clock");
  await put;
});

test("a slow settings post isn't overtaken by the next tap's", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const night = page.getByRole("switch", { name: "Night hours" });
  await expect(night).not.toBeChecked();
  await slowFirstPost(page, 800);
  await night.click();
  await night.click();
  await expect.poll(() => sets(request)).toEqual([{ night: "1" }, { night: "0" }]);
  expect((await deviceState(request)).night).toBe(false);
  await expect(night).not.toBeChecked();
});

test("install updates automatically: off by default, posts 0 and 1, hidden when the firmware has no such setting", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const sw = page.locator('.sw[data-set="autoupd"]');
  await expect(page.locator("#autoupdRow")).toBeVisible();
  await expect(sw).not.toHaveClass(/\bon\b/);
  await sw.click();
  await expectSet(request, { autoupd: "1" });
  await expect(sw).toHaveClass(/\bon\b/);
  await sw.click();
  await expectSet(request, { autoupd: "0" });

  await reset(request, { autoupd: null });
  await page.goto("/");
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#autoupdRow")).toBeHidden();
});

test("follow beta: off by default, posts 0 and 1, hidden when the firmware has no beta channel", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const sw = page.locator('.sw[data-set="beta"]');
  await expect(page.locator("#betaRow")).toBeVisible();
  await expect(sw).not.toHaveClass(/\bon\b/);
  await sw.click();
  await expectSet(request, { beta: "1" });
  await expect(sw).toHaveClass(/\bon\b/);
  await sw.click();
  await expectSet(request, { beta: "0" });

  await reset(request, { beta: null });
  await page.goto("/");
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#betaRow")).toBeHidden();
});

test("the update switches show a tap at once and keep it through a slow re-read", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator('.sw[data-set="autoupd"]')).not.toHaveClass(/\bon\b/);
  await slowReads(page, 1000);
  await page.locator('.sw[data-set="autoupd"]').click();
  await page.locator('.sw[data-set="beta"]').click();
  await staysAs(page.locator('.sw.on[data-set="autoupd"], .sw.on[data-set="beta"]'), ["", ""], 2500);
  expect(await sets(request)).toEqual([{ autoupd: "1" }, { beta: "1" }]);
  const st = await deviceState(request);
  expect([st.autoupd, st.beta]).toEqual([true, true]);
});

test("betas come before their release: the release replaces a beta, and a beta behind the release is no update", async ({ page, request }) => {
  await reset(request, { beta: true });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.6-beta.812", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6-beta.812");
  await expect(page.locator("#fwInstall")).toBeVisible();

  // The next beta is newer than the last.
  entity = { ...fw, value: "1.5.6-beta.813", current_version: "1.5.6-beta.812" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6-beta.813");

  // Follow beta on a panel that already runs the release: that release's beta is behind it.
  entity = { ...fw, value: "1.5.6-beta.813", current_version: "1.5.6" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest beta, v1.5.6");
  await expect(page.locator("#fwInstall")).toBeHidden();
  // Check for updates says nothing about the older beta it found.
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest beta, v1.5.6", { timeout: 8000 });
  await expect(page.locator("#toast")).not.toContainText("Update available");

  // Beta turned off on a beta build: the release it led up to replaces it.
  await reset(request, { beta: false });
  entity = { ...fw, value: "1.5.6", current_version: "1.5.6-beta.813" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  await expect(page.locator("#fwInstall")).toBeVisible();
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#toast")).toHaveText("Update available: v1.5.6", { timeout: 8000 });

  // An older release is still behind a beta of the next one.
  entity = { ...fw, value: "1.5.5", current_version: "1.5.6-beta.813" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v1.5.6-beta.813");
  await expect(page.locator("#fwSub")).toContainText("The newest release is v1.5.5. Nothing to install.");
  await expect(page.locator("#fwInstall")).toBeHidden();

});

test("an update on offer shows a bar at the top of the page with Install", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  await page.setViewportSize({ width: 375, height: 812 });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  const bar = page.locator("#updBar");
  await expect(bar).toContainText("Update available: v1.5.6");
  await expect(bar).toBeInViewport();
  await expect(page.locator("#updInstall")).toBeInViewport();

  // Install asks, as the Firmware box's own button does
  page.once("dialog", (d) => d.accept());
  await page.locator("#updInstall").click();
  await expect(page.locator("#fwText")).toHaveText("Installing v1.5.6");
  await expect(bar).toContainText("Installing v1.5.6. Keep the panel powered.");
  await expect(page.locator("#updInstall")).toBeHidden();

  // Up to date: no bar
  entity = { ...fw, state: "NO UPDATE", value: "1.5.6", current_version: "1.5.6" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("You're up to date, v1.5.6");
  await expect(bar).toBeHidden();

  // Later hides it for that version, across a reload
  entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.reload();
  await expect(bar).toBeVisible();
  await page.locator("#updLater").click();
  await expect(bar).toBeHidden();
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  await expect(bar).toBeHidden();

  // A newer version brings it back, with the overnight word when on
  await reset(request, { autoupd: true });
  entity = { ...fw, value: "1.5.7", current_version: "1.5.5" };
  await page.reload();
  await expect(bar).toContainText("Update available: v1.5.7. It installs on its own between 3 and 5 AM.");

  // An older version on offer is no update
  entity = { ...fw, value: "1.5.4", current_version: "1.5.5" };
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v1.5.5");
  await expect(bar).toBeHidden();
});

test("Follow beta says the firmware box is checking until the beta feed answers", async ({ page, request }) => {
  await reset(request, { beta: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.5", current_version: "1.5.6-beta.813" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v1.5.6-beta.813");
  await page.locator('.sw[data-set="beta"]').click();
  await expectSet(request, { beta: "1" });
  await staysAs(page.locator("#fwText"), ["Checking for the latest beta"], 2000);
  // The beta feed answers.
  entity = { ...fw, value: "1.5.6-beta.812", current_version: "1.5.6-beta.813" };
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest beta, v1.5.6-beta.813", { timeout: 8000 });
  await expect(page.locator("#fwSub")).toContainText("The newest beta is v1.5.6-beta.812.");
});

test("a Follow beta flip made on another page reaches the firmware box with the beta feed's answer", async ({ page, request }) => {
  await reset(request, { beta: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.5", current_version: "1.5.6-beta.813" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v1.5.6-beta.813");
  // Another page turns Follow beta on, and the beta feed answers before this page re-reads the settings.
  await request.post("/gameday/set?beta=1");
  await slowReads(page, 6000);
  entity = { ...fw, value: "1.5.6-beta.812", current_version: "1.5.6-beta.813" };
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest beta, v1.5.6-beta.813", { timeout: 8000 });
  await expect(page.locator("#fwSub")).toContainText("The newest beta is v1.5.6-beta.812.");
});

test("a check right after a Follow beta flip that still finds the release feed's answer keeps checking", async ({ page, request }) => {
  await reset(request, { beta: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: { ...fw, value: "1.5.5", current_version: "1.5.6-beta.813" } }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v1.5.6-beta.813");
  await page.locator('.sw[data-set="beta"]').click();
  await expectSet(request, { beta: "1" });
  // The beta feed hasn't answered yet, so the panel still offers the release feed's version.
  const checked = page.waitForResponse((r) => r.url().includes("/update/Firmware"), { timeout: 8000 });
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await checked;
  await staysAs(page.locator("#fwText"), ["Checking for the latest beta"], 2000);
  await expect(page.locator("#fwInstall")).toBeHidden();
});

test("after a Follow beta flip the other feed's update can't be installed until this feed answers", async ({ page, request }) => {
  await reset(request, { beta: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  await expect(page.locator("#fwInstall")).toBeVisible();
  await page.locator('.sw[data-set="beta"]').click();
  await expectSet(request, { beta: "1" });
  await expect(page.locator("#fwText")).toHaveText("Checking for the latest beta");
  await expect(page.locator("#fwInstall")).toBeHidden();
  await expect(page.locator("#fwSub")).not.toContainText("Release notes");
  // Still the release after a check: no beta answer.
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#toast")).toHaveText("Could not reach the update server. Try again in a minute.", { timeout: 8000 });
  await expect(page.locator("#fwText")).toHaveText("Checking for the latest beta");
  // The beta feed answers.
  entity = { ...fw, value: "1.5.7-beta.3", current_version: "1.5.5" };
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.7-beta.3", { timeout: 8000 });
  await expect(page.locator("#fwInstall")).toBeVisible();
  // Back off: the beta stays until the release answers.
  await page.locator('.sw[data-set="beta"]').click();
  await expectSet(request, { beta: "0" });
  await expect(page.locator("#fwText")).toHaveText("Checking for the latest release");
  await expect(page.locator("#fwInstall")).toBeHidden();
});

test("an install that doesn't start or fails says so at once and brings Install back", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  const entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwInstall")).toBeVisible();
  page.once("dialog", (d) => d.accept());
  await page.locator("#fwInstall").click();
  await expect(page.locator("#fwText")).toHaveText("Installing v1.5.6");
  await expect(page.locator("#gone")).toContainText("Installing v1.5.6");
  // Never went down, still offers it: no install.
  await expect(page.locator("#fwText")).toHaveText("The update to v1.5.6 didn't install", { timeout: 8000 });
  await expect(page.locator("#fwSub")).toContainText("The panel is still on v1.5.5. Install tries again.");
  await expect(page.locator("#fwInstall")).toBeVisible();
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#devicePeek")).toHaveText("Update didn't install");
  // The panel rereads; a newer offer reads as new.
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: { ...entity, value: "1.5.7" } }));
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.7", { timeout: 8000 });
});

test("an install still running keeps waiting for the panel", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwInstall")).toBeVisible();
  entity = { ...entity, state: "INSTALLING" };
  page.once("dialog", (d) => d.accept());
  await page.locator("#fwInstall").click();
  await staysAs(page.locator("#fwText"), ["Installing v1.5.6"], 6000);
  await expect(page.locator("#gone")).toContainText("Installing v1.5.6");
});

test("a setting changed during Check for updates leaves the firmware box checking", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: { ...fw, value: "1.5.6", current_version: "1.5.5" } }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await expect(page.locator("#fwText")).toHaveText("Checking for updates");
  await page.locator('.sw[data-set="autoupd"]').click();
  await staysAs(page.locator("#fwText"), ["Checking for updates"], 2500);
  await expect(page.locator("#fwInstall")).toBeHidden();
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6", { timeout: 8000 });
  await expect(page.locator("#fwSub")).toContainText("It installs on its own between 3 and 5 AM.");
});

test("a setting changed while Check for updates waits for the panel's answer leaves the firmware box checking", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  const entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  // The panel takes 2.5 seconds to answer the check.
  await page.route("**/update/Firmware*", async (route) => {
    await sleep(2500);
    await route.fulfill({ json: entity });
  });
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await sleep(4300);
  await page.locator('.sw[data-set="autoupd"]').click();
  await staysAs(page.locator("#fwText"), ["Checking for updates"], 1500);
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6", { timeout: 8000 });
  await expect(page.locator("#fwSub")).toContainText("It installs on its own between 3 and 5 AM.");
});

test("Check for updates gives up on a panel that never answers", async ({ page, request }) => {
  await reset(request, { autoupd: false });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  const entity = { ...fw, value: "1.5.6", current_version: "1.5.5" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
  await page.route("**/update/Firmware*", () => {});  // never answered
  const btn = page.locator("#actions button", { hasText: /Check/ });
  await btn.click();
  await expect(page.locator("#toast")).toHaveText("Device did not respond", { timeout: 15000 });
  await expect(btn).toHaveText("Check for updates");
  await expect(page.locator("#fwText")).toHaveText("Update available: v1.5.6");
});

test("the firmware box's overnight note shows when the panel's settings land after the update", async ({ page, request }) => {
  await reset(request, { autoupd: true });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: { ...fw, value: "1.5.6", current_version: "1.5.5" } }));
  await slowReads(page, 2500);
  await page.goto("/");
  await expect(page.locator("#fwSub")).toContainText("It installs on its own between 3 and 5 AM.", { timeout: 8000 });
});

test("an update that rolled back says so and still offers Install", async ({ page, request }) => {
  await reset(request, { autoupd: true, update_failed: "2026.10.1" });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
  let entity = { ...fw, value: "2026.10.1", current_version: "2026.10.0" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("The update to v2026.10.1 didn't take and the panel went back to v2026.10.0");
  await expect(page.locator("#fwSub")).toContainText("Install tries it again. It won't install this one on its own.");
  await expect(page.locator("#fwInstall")).toBeVisible();
  let asked = "";
  page.once("dialog", (d) => { asked = d.message(); d.dismiss(); });
  await page.locator("#fwInstall").click();
  expect(asked).toBe("Try v2026.10.1 again? It didn't take last time. The panel will reboot.");

  // Auto update off: nothing to say about the nightly install.
  await reset(request, { update_failed: "2026.10.1" });
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("The update to v2026.10.1 didn't take and the panel went back to v2026.10.0");
  await expect(page.locator("#fwSub")).not.toContainText("on its own");

  // The manifest moved past it: a plain update again.
  entity = { ...fw, value: "2026.10.2", current_version: "2026.10.0" };
  await reset(request, { autoupd: true, update_failed: "2026.10.1" });
  await page.reload();
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.2");
  await expect(page.locator("#fwSub")).toContainText("It installs on its own between 3 and 5 AM.");
});

test("an install that never restarts the panel stops the restart line once the page gives up waiting", async ({ page, request }) => {
  await reset(request);
  let entity = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "",
                 release_url: "", value: "2026.10.1", current_version: "2026.10.0" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.clock.install();
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.1");
  // The panel says it is installing and never restarts.
  entity = { ...entity, state: "INSTALLING" };
  page.once("dialog", (d) => d.accept());
  await page.locator("#fwInstall").click();
  await expect(page.locator("#fwText")).toHaveText("Installing v2026.10.1");
  await expect(page.locator("#gone")).toHaveText("Installing v2026.10.1. This page reloads when the panel is back.");
  await page.clock.fastForward("05:01");
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#fwText")).toHaveText("Installing v2026.10.1");
  // It ends, still offering the same version: Install is back.
  entity = { ...entity, state: "UPDATE AVAILABLE" };
  await page.locator("#actions button", { hasText: "Check for updates" }).click();
  await page.clock.fastForward("00:05");
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.1");
  await expect(page.locator("#fwInstall")).toBeVisible();
});

test("an install the panel never got doesn't claim it's installing", async ({ page, request }) => {
  await reset(request);
  const entity = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "",
                   release_url: "", value: "2026.10.1", current_version: "2026.10.0" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  await page.route("**/update/Firmware/install*", (route) => route.fulfill({ status: 500, body: "" }));
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.1");
  page.once("dialog", (d) => d.accept());
  await page.locator("#fwInstall").click();
  await expect(page.locator("#toast")).toHaveText("Device did not respond (HTTP 500). Try again.");
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.1");
  await expect(page.locator("#fwInstall")).toBeVisible();
});

test("the foot's Help link opens the docs on the site", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const help = page.locator(".foot a", { hasText: "Help" });
  await expect(help).toHaveAttribute("href", "https://apolloautomation.github.io/gameday-scoreboard-main/docs/");
  await expect(help).toHaveAttribute("target", "_blank");
});

test("release notes link to the release's section of the site changelog, a beta to its commit", async ({ page, request }) => {
  await reset(request);
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "" };
  const commit = "https://github.com/ApolloAutomation/gameday-scoreboard-main/commit/abc1234";
  let entity = { ...fw, value: "2026.10.1", current_version: "2026.10.0", release_url: "https://github.com/ApolloAutomation/gameday-scoreboard-main/releases/tag/v2026.10.1" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  const link = page.locator("#fwSub a", { hasText: "Release notes" });
  await page.goto("/");
  await expect(link).toHaveAttribute("href", "https://apolloautomation.github.io/gameday-scoreboard-main/changelog/#v2026.10.1");

  // Up to date: the running release's section.
  entity = { ...fw, state: "NO UPDATE", value: "2026.10.0", current_version: "2026.10.0", release_url: "" };
  await page.reload();
  await expect(link).toHaveAttribute("href", "https://apolloautomation.github.io/gameday-scoreboard-main/changelog/#v2026.10.0");

  // Follow beta on: a beta's notes.
  await reset(request, { beta: true });
  entity = { ...fw, value: "2026.10.1-beta.9", current_version: "2026.10.0", release_url: commit };
  await page.reload();
  await expect(link).toHaveAttribute("href", commit);
});

test("release notes link only to an https address", async ({ page, request }) => {
  await reset(request, { beta: true });
  const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "" };
  let entity = { ...fw, value: "2026.10.1-beta.9", current_version: "2026.10.0", release_url: "javascript:alert(1)" };
  await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
  const link = page.locator("#fwSub a", { hasText: "Release notes" });
  await page.goto("/");
  await expect(page.locator("#fwText")).toHaveText("Update available: v2026.10.1-beta.9");
  await expect(page.locator("#fwInstall")).toBeVisible();
  await expect(link).toHaveCount(0);

  // A release still links to its changelog section.
  await reset(request, { beta: false });
  entity = { ...entity, value: "2026.10.1" };
  await page.reload();
  await expect(link).toHaveAttribute("href", "https://apolloautomation.github.io/gameday-scoreboard-main/changelog/#v2026.10.1");
});

test("timezone follows the browser, or a zone picked by hand", async ({ page, request }) => {
  await reset(request, { tz: 0, tz_name: "US Eastern", tz_auto: true });
  await page.goto("/");
  await expectSet(request, { tz: "1" }); // the browser is pinned to America/Chicago
  await expect(page.locator("#toast")).toHaveText("Timezone set to US Central from this browser");
  await expect(page.locator("#tzline")).toContainText("US Central · set from this browser");

  await page.locator("#tzline .lnk", { hasText: "choose manually" }).click();
  await expect(page.locator("#tzpick")).toBeVisible();
  await page.locator("#tzsel").selectOption({ label: "US Pacific" });
  await expectSet(request, { tzauto: "0", tz: "4" });
  await expect(page.locator("#tzline")).toContainText("US Pacific · chosen by hand");
});

// Ojinaga keeps US Central time and Ciudad Juarez US Mountain time, both on
// US daylight saving dates, so a browser in either sets the matching US zone.
test.describe("a browser in Ojinaga", () => {
  test.use({ timezoneId: "America/Ojinaga" });
  test("sets the panel to US Central", async ({ page, request }) => {
    await reset(request, { tz: 0, tz_name: "US Eastern", tz_auto: true });
    await page.goto("/");
    await expectSet(request, { tz: "1" });
    await expect(page.locator("#toast")).toHaveText("Timezone set to US Central from this browser");
    await expect(page.locator("#tzline")).toContainText("US Central · set from this browser");
  });
});

test.describe("a browser in Ciudad Juarez", () => {
  test.use({ timezoneId: "America/Ciudad_Juarez" });
  test("sets the panel to US Mountain", async ({ page, request }) => {
    await reset(request, { tz: 0, tz_name: "US Eastern", tz_auto: true });
    await page.goto("/");
    await expectSet(request, { tz: "2" });
    await expect(page.locator("#toast")).toHaveText("Timezone set to US Mountain from this browser");
    await expect(page.locator("#tzline")).toContainText("US Mountain · set from this browser");
  });
});

// Canada's own zones, appended after UTC
for (const [iana, name, tz] of [
  ["America/Vancouver", "Canada Pacific", "14"],
  ["America/Edmonton", "Canada Mountain", "15"],
  ["America/Winnipeg", "Canada Central", "16"],
  ["America/Toronto", "Canada Eastern", "17"],
  ["America/Montreal", "Canada Eastern", "17"],
  ["America/Regina", "Canada Mountain", "15"],
  ["America/Whitehorse", "Canada Pacific", "14"],
  ["America/Atikokan", "Canada Central", "16"],
  ["America/Moncton", "Canada Atlantic", "7"],
]) {
  test.describe(`a browser in ${iana}`, () => {
    test.use({ timezoneId: iana });
    test(`sets the panel to ${name}`, async ({ page, request }) => {
      await reset(request, { tz: 0, tz_name: "US Eastern", tz_auto: true });
      await page.goto("/");
      await expectSet(request, { tz });
      await expect(page.locator("#toast")).toHaveText(`Timezone set to ${name} from this browser`);
    });
  });
}

test("every timezone alias names a zone the panel has", () => {
  const fs = require("fs");
  const path = require("path");
  const root = path.join(__dirname, "..", "..");
  const app = fs.readFileSync(path.join(root, "firmware/web/app.js"), "utf8");
  const block = app.match(/const TZ_ALIASES = \{([\s\S]*?)\};/)[1];
  const aliases = [...block.matchAll(/"([^"]+)":\s*"([^"]+)"/g)].map((m) => [m[1], m[2]]);
  const rows = fs.readFileSync(path.join(root, "components/gameday/timezones.h"), "utf8")
    .split("\n").filter((l) => !l.trim().startsWith("//")).join("\n");
  const zones = [...rows.matchAll(/\{"[^"]+",\s*"[^"]+",\s*"([^"]+)"\}/g)].map((m) => m[1]);
  expect(zones).toContain("America/Toronto");
  expect(aliases.length).toBeGreaterThan(20);
  for (const [from, to] of aliases) {
    expect(zones, `${from} goes to ${to}`).toContain(to);
    expect(zones, `${from} has a row of its own`).not.toContain(from);
  }
});

test("the timezone line's choose manually and follow this browser work from the keyboard", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#tzline")).toContainText("US Central · set from this browser");
  const choose = page.locator("#tzline .lnk");
  await expect(choose).toHaveRole("button");
  await choose.focus();
  await expect(choose).toBeFocused();
  await page.keyboard.press("Enter");
  await expect(page.locator("#tzpick")).toBeVisible();

  await reset(request, { tz: 4, tz_name: "US Pacific", tz_auto: false });
  await page.reload();
  const follow = page.getByRole("button", { name: "follow this browser (US Central)" });
  await follow.focus();
  await page.keyboard.press("Enter");
  await expectSet(request, { tzauto: "1" });
});

test("the timezone line's button keeps the keyboard focus through the page's regular re-read", async ({ page, request }) => {
  await reset(request);
  await page.clock.install();
  await page.goto("/");
  await expect(page.locator("#tzline")).toContainText("US Central · set from this browser");
  let reads = 0;
  page.on("request", (r) => { if (r.url().includes("/gameday/state")) reads++; });
  const choose = page.getByRole("button", { name: "choose manually" });
  await choose.focus();
  await page.clock.fastForward(16000);
  await expect.poll(() => reads).toBeGreaterThan(0);
  await sleep(300);
  await expect(choose).toBeFocused();
  await page.keyboard.press("Enter");
  await expect(page.locator("#tzpick")).toBeVisible();
});

test("the panel picker asks first, then posts the new layout", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "2");
  await expect(page.locator("#panels .panelpick.on")).toContainText("One 128x64 panel");
  await expect(page.locator("#panels .panelpick")).toHaveCount(5);
  await expect(page.locator("#wiringRow")).toBeHidden();
  let asked = "";
  page.once("dialog", (d) => { asked = d.message(); d.accept(); });
  await page.locator('#panels .panelpick[data-cols="1"]').click();
  await expectSet(request, { panels: "1" });
  expect(asked).toBe("Restart the panel as 64x64?");
  await expect(page.locator("#toast")).toHaveText("Restarting as 64x64");
  await expect(page.locator('#panels .panelpick[data-cols="2"]')).toBeDisabled();
});

test("cancelling the restart keeps the layout and posts nothing", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  let asked = "";
  page.once("dialog", (d) => { asked = d.message(); d.dismiss(); });
  await page.getByRole("button", { name: "Four 64x64 panels side by side" }).click();
  expect(asked).toBe("Restart the panel as 256x64?");
  await sleep(300);
  expect(await sets(request)).toEqual([]);
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "2");
  await expect(page.getByRole("button", { name: "Four 64x64 panels side by side" })).toBeEnabled();
});

test("three wide and four wide post their counts", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  page.once("dialog", (d) => d.accept());
  await page.getByRole("button", { name: "Three 64x64 panels side by side" }).click();
  await expectSet(request, { panels: "3" });
  await expect(page.locator("#toast")).toHaveText("Restarting as 192x64");
  await reset(request, { panels: 3 });
  await page.reload();
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "3");
  page.once("dialog", (d) => d.accept());
  await page.getByRole("button", { name: "Four 64x64 panels side by side" }).click();
  await expectSet(request, { panels: "4" });
  await expect(page.locator("#toast")).toHaveText("Restarting as 256x64");
});

test("the 2x2 keeps its saved wiring, and on a 2x2 the wiring can be changed", async ({ page, request }) => {
  await reset(request, { wiring: 2 });
  await page.goto("/");
  await expect(page.locator("#wiringRow")).toBeHidden();
  page.once("dialog", (d) => d.accept());
  await page.getByRole("button", { name: "Four 64x64 panels in two rows of two" }).click();
  await expectSet(request, { panels: "2x2", wiring: "2" });
  await expect(page.locator("#toast")).toHaveText("Restarting as 128x128");

  await reset(request, { panels: 2, rows: 2, wiring: 0 });
  await page.reload();
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "2x2");
  await expect(page.locator("#wiringRow")).toBeVisible();
  await expect(page.locator("#wiringSel")).toHaveValue("0");
  // Cancelled: the choice goes back and nothing is sent.
  page.once("dialog", (d) => d.dismiss());
  await page.locator("#wiringSel").selectOption("1");
  await expect(page.locator("#wiringSel")).toHaveValue("0");
  expect(await sets(request)).toEqual([]);
  let asked = "";
  page.once("dialog", (d) => { asked = d.message(); d.accept(); });
  await page.locator("#wiringSel").selectOption("1");
  await expectSet(request, { wiring: "1" });
  expect(asked).toBe("Restart the panel with the new wiring?");
  await expect(page.locator("#toast")).toHaveText("Restarting with the new wiring");
  // Two wide from the 2x2 changes layout
  await reset(request, { panels: 2, rows: 2, wiring: 0 });
  await page.reload();
  page.once("dialog", (d) => d.accept());
  await page.locator('#panels .panelpick[data-cols="2"]').click();
  await expectSet(request, { panels: "2" });
});

test("firmware that sends no rows or wiring shows its count and no wiring choice", async ({ page, request }) => {
  await reset(request, { panels: 1, rows: null, wiring: null });
  await page.goto("/");
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "1");
  await expect(page.locator("#wiringRow")).toBeHidden();
});

test("a layout change the panel never got doesn't claim it's restarting", async ({ page, request }) => {
  await reset(request, {}, ["set"]);
  await page.goto("/");
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "2");
  page.once("dialog", (d) => d.accept());
  await page.locator('#panels .panelpick[data-cols="1"]').click();
  await expect(page.locator("#toast")).toHaveText("Device did not respond (HTTP 500). Try again.");
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator('#panels .panelpick[data-cols="1"]')).toBeEnabled();
  await expect(page.locator("#panels .panelpick.on")).toHaveAttribute("data-cols", "2");
});

test("the device box shows what the panel downloaded", async ({ page, request }) => {
  await reset(request, { read_kb: 850, reads: 1 });
  await page.goto("/");
  await expect(page.locator("#dataUsed")).toHaveText("850 KB in 1 read");

  await reset(request, { read_kb: 14321, reads: 1260 });
  await page.reload();
  await expect(page.locator("#dataUsed")).toHaveText("14.3 MB in 1260 reads");

  // Firmware from before the counter sends neither field.
  await reset(request, { read_kb: null, reads: null });
  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#dataUsed")).toHaveText("");
});

test("diagnostics say why the panel restarted and how it is doing", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#health")).toBeVisible();
  await expect(page.locator("#hStart")).toHaveText("Restart, 2 h 1 min ago");
  await expect(page.locator("#hBoots")).toHaveText("Start 2 since the power came on");
  await expect(page.locator("#hFault")).toHaveText("Crash, 1 d 1 h ago");
  await expect(page.locator("#hHeap")).toHaveText("143 KiB, largest piece 40 KiB");
  await expect(page.locator("#hFlights")).toHaveText("OK, 9 s ago");
  await expect(page.locator("#hFw")).toHaveText("1.5.4 stable, built Oct 17, 8:01 PM");
  // The Wi-Fi object, when there is one, fills in the signal.
  await expect(page.locator("#rssi")).toHaveText("-61 dBm");
  await expect(page.locator("#psram")).toHaveText("4101 KiB");

  // Pulled power: this start is the power coming on, nothing went wrong
  // since, and the flight service didn't answer the last read. No Wi-Fi object, so the
  // signal comes from the health block.
  const h = (await deviceState(request)).health;
  await reset(request, {
    health: { ...h, start: "power", boots: 1, up: 45, fault: undefined, fault_ago: undefined, rssi: undefined,
              flights: 0, flights_ago: 130, channel: "beta" },
    wifi: null,
  });
  await page.reload();
  await expect(page.locator("#hStart")).toHaveText("Power on, 45 s ago");
  await expect(page.locator("#hBoots")).toHaveText("");
  await expect(page.locator("#hFault")).toHaveText("None");
  await expect(page.locator("#hFlights")).toHaveText("No answer, 2 min ago");
  await expect(page.locator("#hFw")).toHaveText("1.5.4 beta, built Oct 17, 8:01 PM");
  await expect(page.locator("#rssi")).toHaveText("Not connected");

  // A brownout whose time isn't known, before the first read.
  await reset(request, {
    health: { ...h, start: "brownout", fault: "brownout", fault_ago: undefined, flights: undefined, flights_ago: undefined },
  });
  await page.reload();
  await expect(page.locator("#hStart")).toHaveText("Power dip (brownout), 2 h 1 min ago");
  await expect(page.locator("#hFault")).toHaveText("Power dip (brownout)");
  await expect(page.locator("#hFlights")).toHaveText("None yet");

  // Firmware from before the health block.
  await reset(request, { health: null });
  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#health")).toBeHidden();

  // An empty block (the firmware's fallback when it doesn't fit) counts as none.
  await reset(request, { health: {} });
  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#health")).toBeHidden();
});

test("a hot or under-powered panel says why it is dimmed, and the power cap clears", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#hTemp")).toHaveText("47 C");
  await expect(page.locator("#hPower")).toHaveText("0");
  await expect(page.locator("#guard")).toBeHidden();

  const h = (await deviceState(request)).health;
  await reset(request, { health: { ...h, temp: 78.4, heat: 2 } });
  await page.reload();
  await expect(page.locator("#guard")).toBeVisible();
  await expect(page.locator("#guardName")).toHaveText("Too warm, dimming");
  await expect(page.locator("#guardText")).toContainText("at 45% of its brightness");
  await expect(page.locator("#guardClear")).toBeHidden();
  await expect(page.locator("#hTemp")).toHaveText("78 C, dimmed to 45%");

  // The power cap wins over the heat, and Clear posts power_ok.
  await reset(request, { health: { ...h, heat: 1, brownouts: 3, power: "capped" } });
  await page.reload();
  await expect(page.locator("#guardName")).toHaveText("Check the power supply");
  await expect(page.locator("#hPower")).toHaveText("3, brightness capped");
  await page.locator("#guardClear").click();
  await expect.poll(async () =>
    (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/action").map((p) => p.q.do),
  ).toContain("power_ok");
  await expect(page.locator("#guardName")).toHaveText("Too warm, dimming");
  await expect(page.locator("#guardClear")).toBeHidden();

  // Before the first temperature reading there is no temperature row.
  await reset(request, { health: { ...h, temp: undefined } });
  await page.reload();
  await expect(page.locator("#hPower")).toHaveText("0");
  await expect(page.locator("#hTempRow")).toBeHidden();

  // Firmware from before the guard sends none of its keys.
  await reset(request, { health: { ...h, temp: undefined, heat: undefined, brownouts: undefined, power: undefined } });
  await page.reload();
  await expect(page.locator("#hFault")).toHaveText("Crash, 1 d 1 h ago");
  await expect(page.locator("#hPowerRow")).toBeHidden();
  await expect(page.locator("#guard")).toBeHidden();
});

test("the color test starts from the Device card", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await page.locator("#colorTest").click();
  await expect(page.locator("#toast")).toHaveText("Color test is on the panel for a minute");
  const log = await (await request.get("/_log")).json();
  expect(log.filter((p) => p.path === "/gameday/action").map((p) => p.q)).toEqual([{ do: "colors" }]);
});

test("a Wi-Fi network can be added and moved up, its password only in the request body", async ({ page, request }) => {
  await reset(request);
  const urls = [];
  page.on("request", (r) => urls.push(r.url()));
  await page.goto("/");
  const rows = page.locator("#nets .ctl");
  const names = () => rows.locator("label").evaluateAll((l) => l.map((x) => x.firstChild.textContent));
  const posts = async () =>
    (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/wifi");
  await expect(rows).toHaveCount(2);
  await expect(page.locator("#netPass")).toHaveAttribute("type", "password");

  // Nothing typed: no request.
  await page.click("#netAdd");
  await expect(page.locator("#netMsg")).toHaveText("Enter the Wi-Fi name.");
  expect(await posts()).toEqual([]);

  // Too short: the panel says so and the form keeps what was typed.
  await page.fill("#netName", " Caf\u00e9 & Bar ");
  await page.fill("#netPass", "short");
  await page.click("#netAdd");
  await expect(page.locator("#netMsg")).toHaveText("A Wi-Fi password is 8 to 63 characters.");
  await expect(page.locator("#netPass")).toHaveValue("short");

  await page.click("#netShow");
  await expect(page.locator("#netPass")).toHaveAttribute("type", "text");
  await page.fill("#netPass", "p&ss+w rd=1%");
  await page.locator("#netPass").press("Enter");
  await expect(page.locator("#toast")).toHaveText("Added Caf\u00e9 & Bar");
  await expect(page.locator("#netMsg")).toBeHidden();
  await expect(page.locator("#netPass")).toHaveValue("");
  await expect(page.locator("#netPass")).toHaveAttribute("type", "password");
  await expect.poll(names).toEqual(["Home", "iPhone", "Caf\u00e9 & Bar"]);
  expect((await posts()).pop()).toEqual(
    { path: "/gameday/wifi", q: {}, form: { add: "Caf\u00e9 & Bar", password: "p&ss+w rd=1%" } });
  expect(urls.filter((u) => /password|p%26ss/.test(u))).toEqual([]);

  // The first has nowhere to go; the last moves up one place at a time.
  await expect(rows.nth(0).getByText("Move up")).toHaveCount(0);
  await rows.nth(2).getByText("Move up").click();
  await expect.poll(names).toEqual(["Home", "Caf\u00e9 & Bar", "iPhone"]);
  await rows.nth(1).getByText("Move up").click();
  await expect.poll(names).toEqual(["Caf\u00e9 & Bar", "Home", "iPhone"]);
  await expect(rows.nth(0).locator("small")).toHaveText("Tried first");

  // A saved name takes a new password and keeps its place; a blank one is refused.
  await page.fill("#netName", "iPhone");
  await page.click("#netAdd");
  await expect(page.locator("#netMsg")).toHaveText("That network is already saved. Enter its password to change it.");
  await page.fill("#netPass", "new-password");
  await page.click("#netAdd");
  await expect(page.locator("#toast")).toHaveText("Saved the new password for iPhone");
  await expect.poll(names).toEqual(["Caf\u00e9 & Bar", "Home", "iPhone"]);

  // Five is all it keeps.
  await reset(request, {}, [], ["a", "b", "c", "d", "e"].map((ssid) => ({ ssid, connected: false })));
  await page.reload();
  await expect(page.locator("#netRoom")).toHaveText(/^All 5 places are taken/);
  await page.fill("#netName", "f");
  await page.click("#netAdd");
  await expect(page.locator("#netMsg")).toHaveText("The list is full. Forget a network first.");
});

test("saved Wi-Fi networks are listed in order and one can be forgotten", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  const rows = page.locator("#nets .ctl");
  await expect(page.locator("#netsCard")).toBeVisible();
  await expect(rows).toHaveCount(2);
  await expect(rows.nth(0).locator("label")).toContainText("Home");
  await expect(rows.nth(0).locator("label small")).toHaveText("Connected");
  await expect(rows.nth(1).locator("label")).toContainText("iPhone");
  await expect(page.locator("#netsEmpty")).toBeHidden();
  await expect(page.locator("#netsCard > p.hint").first()).toHaveText(
    "When it starts, the panel tries these from the top and joins the first one that works."
    + " It stays on that one until it loses it or restarts.");

  // Forget asks first; declining posts nothing.
  page.once("dialog", (d) => d.dismiss());
  await rows.nth(1).getByText("Forget").click();
  await sleep(300);
  const forgets = async () =>
    (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/wifi").map((p) => p.q);
  expect(await forgets()).toEqual([]);

  page.once("dialog", (d) => d.accept());
  await rows.nth(1).getByText("Forget").click();
  await expect.poll(forgets).toEqual([{ forget: "iPhone" }]);
  await expect(page.locator("#toast")).toHaveText("Forgot iPhone");
  await expect(rows).toHaveCount(1);
  await expect(rows.nth(0).locator("label")).toContainText("Home");

  // Forgetting the last one leaves the empty line. The panel stays on it and
  // joins it again, since ESPHome's own slot keeps the last network.
  page.once("dialog", (d) => d.accept());
  await rows.nth(0).getByText("Forget").click();
  await expect(rows).toHaveCount(0);
  await expect(page.locator("#netsEmpty")).toBeVisible();
  await expect(page.locator("#toast")).toHaveText("Forgot Home; the panel keeps using it and saves it again when it reconnects");

  // The connected one, with another saved: it stays only until that
  // connection drops or the panel restarts.
  await reset(request);
  await page.reload();
  await expect(rows).toHaveCount(2);
  page.once("dialog", (d) => d.accept());
  await rows.nth(0).getByText("Forget").click();
  await expect(page.locator("#toast")).toHaveText("Forgot Home; it stays connected until this connection drops or the panel restarts");

  // Firmware without the list: the section stays hidden.
  await reset(request, {}, [], null);
  await page.goto("/");
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#netsCard")).toBeHidden();
});

test("a Wi-Fi that wants a sign-in is said at the top of the page", async ({ page, request }) => {
  await reset(request, { captive: true, misses: 1 });
  await page.goto("/");
  await expect(page.locator("#gone")).toHaveText("The panel's Wi-Fi needs a sign-in");
  await expect(page.locator("#gone")).toBeVisible();

  // Cleared: the line goes
  await reset(request, { captive: false });
  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#gone")).toBeHidden();
});

test("says when the panel stops answering, and clears it when the panel is back", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await expect(page.locator("#gone")).toBeHidden();

  // The panel drops off the network: the stream ends and the state read gets no answer.
  await reset(request, {}, ["down"]);
  await expect(page.locator("#gone")).toHaveText(/^Panel not answering since \d{1,2}:\d{2}\s[AP]M$/);
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);

  // Back: the next poll answers and the stream reopens without waiting out its retry.
  await reset(request);
  await expect(page.locator("#gone")).toBeHidden({ timeout: 20000 });
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
});

test("a dropped stream alone doesn't call the panel gone", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  // A phone waking up, or the stream refused: the page asks the panel, and it answers.
  await reset(request, {}, ["events"]);
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);
  await staysAs(page.locator("#gone:visible"), [], 2000);
  await reset(request);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/, { timeout: 20000 });
  await expect(page.locator("#gone")).toBeHidden();
});

// Logs each stream: opened at, others open, failed at
const watchStreams = (page) => page.addInitScript(() => {
  const Real = window.EventSource;
  window.__streams = [];
  window.EventSource = class extends Real {
    constructor(...args) {
      const open = window.__streams.filter((s) => s.es.readyState !== 2).length;
      super(...args);
      const rec = { at: Date.now(), open, failed: 0, es: this };
      window.__streams.push(rec);
      this.addEventListener("error", () => { if (!rec.failed) rec.failed = Date.now(); });
    }
  };
});
const streams = (page) => page.evaluate(() => window.__streams.map(({ es, ...r }) => ({ ...r, state: es.readyState })));
// Waits until the nth stream fails, then its read
const failed = async (page, n) => {
  await expect.poll(async () => {
    const s = await streams(page);
    return s.length === n && s[n - 1].failed > 0;
  }, { timeout: 15000 }).toBe(true);
  await sleep(300);
};
// The panel pings the page's stream
const ping = (page) => page.evaluate(() => window.__streams.at(-1).es.dispatchEvent(new MessageEvent("ping")));
// A phone locking (true) or waking (false)
const setHidden = (page, hidden) => page.evaluate((h) => {
  Object.defineProperty(document, "hidden", { configurable: true, get: () => h });
  Object.defineProperty(document, "visibilityState", { configurable: true, get: () => (h ? "hidden" : "visible") });
  document.dispatchEvent(new Event("visibilitychange"));
}, hidden);

test("the page loads no script but the panel's own and opens one event stream", async ({ page, request, baseURL }) => {
  await watchStreams(page);
  await reset(request);
  const scripts = [];
  page.on("request", (r) => { if (r.resourceType() === "script") scripts.push(r.url()); });
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator("#hostname")).not.toBeEmpty();
  // ESPHome's shell, without its own page app
  const shell = await (await request.get("/")).text();
  expect(shell.match(/<script[^>]*>/g)).toEqual(["<script type=module src=/0.js>"]);
  expect(scripts).toEqual([baseURL + "/0.js"]);
  await sleep(1000);
  expect(await streams(page)).toEqual([expect.objectContaining({ open: 0, failed: 0, state: 1 })]);
  // ESPHome's page app set these
  await expect(page).toHaveTitle("Flight display 2f6a70");
  const root = await page.evaluate(() => [document.documentElement.lang, getComputedStyle(document.documentElement).colorScheme]);
  expect(root).toEqual(["en", "light dark"]);
});

test.describe("on a phone", () => {
  // Chromium reads the viewport meta only when mobile
  const { defaultBrowserType, ...phone } = base.devices["iPhone 13"];
  test.use(phone);
  test("the page is as wide as the phone's screen, not a zoomed-out desktop page", async ({ page, request }) => {
    await reset(request);
    await page.goto("/");
    await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
    expect(await page.evaluate(() => [window.innerWidth, window.visualViewport.scale])).toEqual([390, 1]);
  });
});

test("a stream the panel keeps dropping is closed and reopened after 2 s, then 4 s, doubling up to a minute, one at a time, and one that held a minute starts over at 2 s", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  await page.clock.install();
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);

  // Every session ends right after its first events.
  await reset(request, {}, ["events_end"]);
  await failed(page, 3);
  let s = await streams(page);
  expect(s[1].at - s[0].failed).toBeGreaterThanOrEqual(1900);
  expect(s[1].at - s[0].failed).toBeLessThan(3500);
  expect(s[2].at - s[1].failed).toBeGreaterThanOrEqual(3900);
  expect(s[2].at - s[1].failed).toBeLessThan(5500);
  // Longer waits on a faked clock: none 3 s early
  let n = 3;
  for (const wait of [8000, 16000, 32000, 60000, 60000]) {
    await page.clock.fastForward(wait - 3000);
    await sleep(200);
    expect((await streams(page)).length).toBe(n);
    await page.clock.fastForward(3000);
    await failed(page, ++n);
  }
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);

  // The next one holds and is heard for a minute
  await reset(request);
  await page.clock.fastForward(60000);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  for (let heard = 0; heard < 3; heard++) {
    await sleep(300);
    await page.clock.fastForward(21000);
    await ping(page);
  }
  await sleep(300);
  expect((await streams(page)).length).toBe(++n);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  // Dropped now, it's reopened after 2 s again
  await reset(request, {}, ["events"]);
  await failed(page, n + 1);
  s = await streams(page);
  expect(s[n].at - s[n - 1].failed).toBeGreaterThanOrEqual(1900);
  expect(s[n].at - s[n - 1].failed).toBeLessThan(3500);
  // Never two at once, each closed by the page
  expect(s.map((x) => x.open)).toEqual(s.map(() => 0));
  expect(s.map((x) => x.state)).toEqual(s.map(() => 2));
});

test("a quiet stream is dropped when the panel answers a state read, and reopened", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  await page.clock.install();
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await sleep(300);
  // 36 s unheard, then the regular re-read is answered
  await page.clock.fastForward(36000);
  await expect.poll(async () => (await streams(page))[0].state).toBe(2);
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/, { timeout: 5000 });
  expect(await streams(page)).toEqual([
    expect.objectContaining({ open: 0, failed: 0, state: 2 }), expect.objectContaining({ open: 0, state: 1 })]);
});

test("a panel that answers again after not answering gets its stream back at once, not after the wait", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  await page.clock.install();
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await reset(request, {}, ["down"]);
  await expect(page.locator("#gone")).toHaveText(/^Panel not answering since/);
  // Four more tries fail: the next is 32 s off
  let n = 1;
  for (const wait of [2000, 4000, 8000, 16000]) {
    await failed(page, n++);
    await page.clock.fastForward(wait);
  }
  await failed(page, n);
  // The panel is back: the regular re-read finds it
  await reset(request);
  await page.clock.fastForward(15000);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/, { timeout: 3000 });
  await expect(page.locator("#gone")).toBeHidden();
  const s = await streams(page);
  expect(s.length).toBe(n + 1);
  expect(s[n].at - s[n - 1].failed).toBeLessThan(20000);
  expect(s.map((x) => x.open)).toEqual(s.map(() => 0));
});

test("a stream that drops while the page is hidden waits until the page is shown, then reopens at once", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  // Shown again with its stream fine: nothing reopens.
  await setHidden(page, true);
  await setHidden(page, false);
  await sleep(500);
  expect((await streams(page)).length).toBe(1);

  // Hidden, the stream drops; the panel recovers meanwhile
  await setHidden(page, true);
  await reset(request, {}, ["events"]);
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);
  await reset(request);
  await sleep(3000);
  expect((await streams(page)).length).toBe(1);
  await setHidden(page, false);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/, { timeout: 1500 });
  expect((await streams(page)).length).toBe(2);
});

test("a stream gone quiet while the phone slept is reopened when the page is shown, and so is one the browser's back/forward cache dropped", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  // A minute passes unheard: the session died during sleep
  const woke = await page.evaluate(() => {
    const now = Date.now;
    Date.now = () => now() + 60000;
    document.dispatchEvent(new Event("visibilitychange"));
    return Date.now();
  });
  await expect.poll(async () => (await streams(page)).length).toBe(2);
  expect((await streams(page))[1].at - woke).toBeLessThan(500);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);

  // Restored from the cache: reopened once 2 s have passed
  const dot = await page.evaluate(() => {
    window.dispatchEvent(new PageTransitionEvent("pageshow", { persisted: true }));
    return document.querySelector("#conn").className;
  });
  expect(dot).not.toMatch(/\bon\b/);
  await expect.poll(async () => (await streams(page)).length).toBe(3);
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  const s = await streams(page);
  expect(s[2].at - s[1].at).toBeGreaterThanOrEqual(1900);
  expect(s.map((x) => [x.open, x.failed, x.state])).toEqual([[0, 0, 2], [0, 0, 2], [0, 0, 1]]);
});

test("Reboot says it's restarting and reloads when the panel is back", async ({ page, request }) => {
  await watchStreams(page);
  await reset(request);
  page.on("dialog", (d) => d.accept());
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await page.locator("#dangerActions button", { hasText: "Reboot" }).click();
  const restarting = "Restarting. This page reconnects when the panel is back.";
  await expect(page.locator("#gone")).toHaveText(restarting);
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);

  // Down for a few seconds, then back: the page reloads on its own.
  await reset(request, {}, ["down"]);
  await sleep(4500);
  await expect(page.locator("#gone")).toHaveText(restarting);
  // No stream meanwhile, not even when the network comes back
  await page.evaluate(() => window.dispatchEvent(new Event("online")));
  expect(await streams(page)).toEqual([expect.objectContaining({ state: 2 })]);
  const reloaded = page.waitForEvent("load", { timeout: 10000 });
  await reset(request);
  await reloaded;
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator("#gone")).toBeHidden();
});

test("both resets say the panel restarts into setup and the page won't reconnect", async ({ page, request, baseURL }) => {
  await reset(request);
  page.on("dialog", (d) => d.accept());
  await page.goto("/");
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await page.locator("#dangerActions button", { hasText: "Reset Wi-Fi" }).click();
  await expect(page.locator("#gone")).toHaveText(
    "The panel is restarting into Wi-Fi setup for 15 minutes, so this page won't reconnect. Its settings are kept,"
    + " and unplugging it and plugging it back in takes it back to the Wi-Fi it already knows."
    + " To set it up again, join its \"Flight Setup 2f6a70\" Wi-Fi.");
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);

  await page.reload();
  await expect(page.locator("#hostname")).not.toBeEmpty();
  await page.locator("#dangerActions button", { hasText: "Factory reset" }).click();
  await expect(page.locator("#gone")).toHaveText(
    "The panel is restarting into setup with everything erased, so this page won't reconnect."
    + " To set it up again, join its \"Flight Setup 2f6a70\" Wi-Fi.");
  // The mock still answers, but the page has stopped asking it.
  const asked = [];
  page.on("request", (r) => { if (r.url().startsWith(baseURL)) asked.push(r.url()); });
  await page.evaluate(() => window.dispatchEvent(new Event("online")));
  await sleep(1500);
  expect(asked).toEqual([]);
  await expect(page.locator("#conn")).not.toHaveClass(/\bon\b/);
});

test("a reset the panel never got doesn't claim it's resetting", async ({ page, request }) => {
  await reset(request);
  page.on("dialog", (d) => d.accept());
  await page.goto("/");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await page.route("**/button/**", (route) => route.fulfill({ status: 500, body: "" }));
  await page.locator("#dangerActions button", { hasText: "Factory reset" }).click();
  await expect(page.locator("#toast")).toHaveText("Device did not respond (HTTP 500). Try again.");
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
});
const BROOKLYN = { results: [
  { name: "Brooklyn", latitude: 40.6501, longitude: -73.94958, admin1: "New York", country: "United States" },
  { name: "Brooklyn", latitude: 41.73361, longitude: -92.44546, admin1: "Iowa", country: "United States" },
] };

test("followed flights: add, refuse, remove, settings and samples", async ({ page, request }) => {
  const follow = { start: 2, keep: 30, stay: true, sec: 8, speed: "auto", sample: false, people: [] };
  await reset(request, { flights: { home: "", place: "", radius: 10, radius_unit: "mi", receiver: "", units: "imperial", follow } });
  await page.goto("/");
  const card = page.locator("#followCard");
  if (!(await card.evaluate((d) => d.open))) await card.locator("summary").click();
  await expect(page.locator("#followSum")).toHaveText("Nobody yet");
  const add = page.getByRole("button", { name: "Add flight" });
  await page.getByLabel("Name on the display").fill("Alex");
  await add.click();
  await expect(page.locator("#followMsg")).toHaveText("Type a flight number, like DL1234.");
  await page.getByLabel("Flight number").fill("zz 12");
  await add.click();
  await expect(page.locator("#followMsg")).toContainText("doesn't know the airline in ZZ12");
  await page.getByLabel("Flight number").fill("dl 1234");
  await page.locator("#followDep").fill("2026-12-24T12:05");
  await page.locator("#followArr").fill("2026-12-24T10:00");
  await add.click();
  await expect(page.locator("#followMsg")).toHaveText("The arrival has to be after the departure.");
  await page.locator("#followArr").fill("2026-12-24T16:52");
  await add.click();
  // US Central, as the browser is
  await expectSet(request, { flyfollow: "Alex,DL1234,1798135500,1798152720" });
  await expect(page.locator("#followPeople .ctl")).toHaveCount(1);
  await expect(page.locator("#followPeople")).toContainText("DL1234. Departs Dec 24, 12:05");
  await expect(page.locator("#followName")).toHaveValue("");
  await page.locator("#followStay").selectOption("0");
  await expectSet(request, { flyfolstay: "0" });
  await page.locator("#followSpeed").selectOption("kt");
  await expectSet(request, { flyfolspeed: "kt" });
  await page.getByRole("button", { name: "Show samples" }).click();
  await expectSet(request, { flyfolsample: "1" });
  await expect(page.locator("#followSample")).toHaveText("Stop");
  if (process.env.SHOT) await card.screenshot({ path: process.env.SHOT });
  await page.getByRole("button", { name: "Remove Alex, DL1234" }).click();
  await expectSet(request, { flyfollow: "none" });
  await expect(page.locator("#followPeople .ctl")).toHaveCount(0);
});

test("followed flights: connect a Flighty calendar, its states, name and disconnect", async ({ page, request }) => {
  const base = { home: "", place: "", radius: 10, radius_unit: "mi", receiver: "", units: "imperial" };
  const follow = { start: 2, keep: 30, stay: true, sec: 8, speed: "auto", sample: false, people: [], link: { on: false, name: "Pilot" } };
  await reset(request, { flights: { ...base, follow } });
  await page.goto("/");
  const card = page.locator("#followCard");
  if (!(await card.evaluate((d) => d.open))) await card.locator("summary").click();
  await expect(page.locator("#linkSay")).toContainText("Not connected");
  await expect(page.locator("#linkNameForm")).toBeHidden();
  const url = page.getByLabel("Calendar script address"), id = "AKfycb" + "x".repeat(60);
  await url.fill("https://script.google.com/macros/s/" + id + "/dev");
  await page.getByRole("button", { name: "Connect", exact: true }).click();
  await expect(page.locator("#linkMsg")).toContainText("ends with /exec");
  await url.fill("https://script.google.com/macros/s/" + id + "/exec");
  await page.getByRole("button", { name: "Connect", exact: true }).click();
  await expectSet(request, { flylink: "https://script.google.com/macros/s/" + id + "/exec" });
  await expect(page.locator("#linkSay")).toHaveText("Connecting…");
  await expect(page.locator("#linkForm")).toBeHidden();
  await page.getByLabel("Name to show").fill("Alex");
  await page.getByLabel("Name to show").press("Enter");
  await expectSet(request, { flylinkname: "Alex" });
  const link = { on: true, name: "Alex", status: "ok", ago: 240, unread: 1,
    flights: [{ name: "<b>Sam", flight: "DL1234", dep: 1798135500, arr: 1798152720, state: "air" }] };
  await reset(request, { flights: { ...base, follow: { ...follow, link } } });
  await page.reload();
  if (!(await card.evaluate((d) => d.open))) await card.locator("summary").click();
  await expect(page.locator("#linkSay")).toHaveText("Read 4 minutes ago. 1 flight coming up. 1 event wasn't understood.");
  await expect(page.locator("#linkPeople")).toContainText("<b>SamDL1234. In the air. Departs Dec 24, 12:05");
  await expect(page.locator("#followSum")).toHaveText("1 in the air");
  if (process.env.SHOT) await card.screenshot({ path: process.env.SHOT });
  await page.getByRole("button", { name: "Read now" }).click();
  await expectSet(request, { flylinkread: "1" });
  await page.getByRole("button", { name: "Disconnect" }).click();
  await expectSet(request, { flylink: "none" });
  await expect(page.locator("#linkSay")).toContainText("Not connected");
});

test("the Flight Tracker card finds a home by name and keeps the radius and receiver", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  let asked = "";
  await page.route("https://geocoding-api.open-meteo.com/**", (route) => {
    asked = new URL(route.request().url()).searchParams.get("name");
    return route.fulfill({ json: BROOKLYN });
  });
  await page.reload();
  const card = page.locator("#flightCard");
  await expect(card).toBeVisible();
  await expect(page.locator("#flightSum")).toHaveText("No location yet");
  await expect(page.locator("#flightNow")).toHaveText("Set a home location to see the planes near it.");
  await page.getByRole("textbox", { name: "Home location" }).fill("Brooklyn");
  await page.getByRole("button", { name: "Find" }).click();
  const picks = page.locator("#flightPicks button");
  await expect(picks).toHaveText(["Brooklyn, New York, United States", "Brooklyn, Iowa, United States"]);
  expect(asked).toBe("Brooklyn");
  await picks.first().click();
  await expectSet(request, { flyhome: "40.6501,-73.9496", flyplace: "Brooklyn, New York, United States" });
  await expect(page.locator("#flightPicks")).toBeHidden();
  await expect(page.locator("#flightHome")).toHaveText("Brooklyn, New York, United States (40.6501, -73.9496)");
  await expect(page.locator("#flightSum")).toHaveText("Brooklyn, New York, United States");
  await expect(page.locator("#flightNow")).toHaveText(
    "Looking for planes.");

  const radius = page.getByRole("combobox", { name: /^Within/ });
  await expect(radius.locator("option")).toHaveText(["5 mi", "10 mi", "15 mi", "25 mi", "50 mi", "100 mi"]);
  await expect(radius).toHaveValue("10mi");
  await radius.selectOption({ label: "25 mi" });
  await expectSet(request, { flyradius: "25mi" });
  await expect(radius).toHaveValue("25mi");

  await page.getByRole("textbox", { name: "Your own receiver" }).fill("my pi");
  await page.getByRole("button", { name: "Save" }).click();
  await expect(page.locator("#flightMsg")).toHaveText("A receiver's address has no spaces, like 192.168.1.50.");
  await page.getByRole("textbox", { name: "Your own receiver" }).fill("192.168.1.50");
  await page.getByRole("button", { name: "Save" }).click();
  await expectSet(request, { flyreceiver: "192.168.1.50" });
  await expect(page.locator("#flightMsg")).toBeHidden();

  const st = await deviceState(request);
  expect(st.flights).toEqual({ home: "40.6501,-73.9496", place: "Brooklyn, New York, United States", radius: 25,
                               radius_unit: "mi", receiver: "192.168.1.50", units: "imperial" });
  expect(st.display_now).toBe("flights");

  await page.locator("#flightClear").click();
  await expectSet(request, { flyhome: "none" });
  await expect(page.locator("#flightHomeRow")).toBeHidden();
  expect((await deviceState(request)).flights.place).toBe("");
});

test("the Flight Tracker card takes a latitude and longitude and says where the planes come from", async ({ page, request }) => {
  await reset(request, { tz: 11, display: 3,
                         flights: { home: "48.1374,11.5755", place: "Munich", status: "ok", source: "adsbfi", planes: 12 } });
  await page.route("https://geocoding-api.open-meteo.com/**", (route) => route.abort());
  await page.goto("/");
  await expect(page.locator("#flightNow")).toHaveText("12 planes nearby, from adsb.fi while Flightradar24 is out.");
  const radius = page.getByRole("combobox", { name: /^Within/ });
  // Choices in the panel's units, plus the radius it has.
  await expect(radius.locator("option")).toHaveText(["5 km", "10 km", "25 km", "50 km", "100 km", "150 km", "10 mi"]);
  await expect(radius).toHaveValue("10mi");
  const where = page.getByRole("textbox", { name: "Home location" });
  await where.fill("95, 10");
  await where.press("Enter");
  await expect(page.locator("#flightMsg")).toHaveText("Latitude goes from -90 to 90 and longitude from -180 to 180.");
  await where.fill("51.5 -0.12");
  await page.getByRole("button", { name: "Find" }).click();
  await expectSet(request, { flyhome: "51.5000,-0.1200", flyplace: "" });
  await expect(page.locator("#flightHome")).toHaveText("51.5000, -0.1200");
  await where.fill("Atlantis");
  await page.getByRole("button", { name: "Find" }).click();
  await expect(page.locator("#flightMsg")).toHaveText(
    "Couldn't reach the place search. Type the latitude and longitude instead, like 40.64, -73.78.");

  await reset(request, { flights: { home: "48.1374,11.5755", status: "failing" } });
  await page.reload();
  await expect(page.locator("#flightNow")).toHaveText(
    "Can't reach the flight data right now. The panel keeps trying.");

  // Near the 180th meridian adsb.fi is read on purpose
  await reset(request, { flights: { home: "-16.4300,179.3800", status: "ok", source: "adsbfi", planes: 3, fr24: "skip" } });
  await page.reload();
  await expect(page.locator("#flightNow")).toHaveText("3 planes nearby, from adsb.fi.");

  // Nothing within the distance: it says how far it looked
  await reset(request, { flights: { home: "48.1374,11.5755", status: "wide", source: "fr24", planes: 2, wide: 50,
                                    radius: 10, radius_unit: "km" } });
  await page.reload();
  await expect(page.locator("#flightNow")).toHaveText(
    "No planes within 10 km; showing the nearest, up to 50 km away, from Flightradar24.");
  await reset(request, { tz: 11,
                         flights: { home: "48.1374,11.5755", status: "ok", source: "fr24", planes: 0, wide: 400,
                                    radius: 10, radius_unit: "km" } });
  await page.reload();
  await expect(page.locator("#flightNow")).toHaveText("No planes nearby right now, out to 400 km, from Flightradar24.");
  // A new distance starts over at it
  await page.getByRole("combobox", { name: /^Within/ }).selectOption("25km");
  await expectSet(request, { flyradius: "25km" });
  const st = await deviceState(request);
  expect(st.flights.wide).toBeUndefined();
  expect(st.flights.radius).toBe(25);

  // Picked, with the night clock up and an old count
  await reset(request, { night_now: true,
                         flights: { home: "48.1374,11.5755", status: "old", source: "fr24", planes: 12 } });
  await page.reload();
  await expect(page.locator("#flightNow")).toHaveText("Not reading planes now: the panel reads them only while "
    + "they are on it. The clock is up for the night hours, and the planes come back after them.");
});

// Planespotters' photo API: by hex, then by registration.
const PNG_1PX = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg==", "base64");
const spotted = (id, by) => ({ photos: [{
  id,
  thumbnail: { src: `https://t.plnspttrs.net/1/${id}_t.jpg`, size: { width: 200, height: 133 } },
  thumbnail_large: { src: `https://t.plnspttrs.net/1/${id}_280.jpg`, size: { width: 420, height: 280 } },
  link: `https://www.planespotters.net/photo/${id}/n?utm_source=api`,
  photographer: by,
}] });
const NYC_PLANES = { home: "40.7100,-74.0100", status: "ok", source: "fr24", planes: 12 };
// answers by path, like "hex/accd69"; "down" fails the read
const routePhotos = async (page, answers) => {
  const asked = [];
  await page.route("https://api.planespotters.net/**", (route) => {
    const path = new URL(route.request().url()).pathname.replace("/pub/photos/", "");
    asked.push(path);
    const a = answers[path];
    return a === "down" ? route.abort() : route.fulfill({ json: a || { photos: [] } });
  });
  await page.route("https://t.plnspttrs.net/**", (route) => route.fulfill({ contentType: "image/png", body: PNG_1PX }));
  return asked;
};

test("the Flight Tracker card shows the card's plane's photo with its photographer and a link", async ({ page, request }) => {
  const asked = await routePhotos(page, {
    "hex/accd69": spotted("1987790", "Jay Huang"),
    "reg/N594JB": spotted("1871733", "Gerrit Griem"),
  });
  const show = (flights) => reset(request, { flights: { ...NYC_PLANES, ...flights } });
  await show({ nearest: "DAL1011", nearest_hex: "accd69", nearest_reg: "N924DZ" });
  await page.clock.install();
  await page.goto("/");
  const fig = page.locator("#flightPhoto");
  const img = page.locator("#flightPhotoImg");
  const by = page.locator("#flightPhotoBy");
  await expect(fig).toBeVisible();
  await expect(img).toHaveAttribute("src", "https://t.plnspttrs.net/1/1987790_280.jpg");
  await expect(img).toHaveAttribute("alt", "Photo of DAL1011");
  await expect(page.locator("#flightPhotoOf")).toHaveText("DAL1011");
  await expect(by).toHaveText("Photo: Jay Huang, Planespotters.net");
  await expect(by).toHaveAttribute("href", "https://www.planespotters.net/photo/1987790/n?utm_source=api");
  await expect(page.locator("#flightPhotoLink")).toHaveAttribute("href", "https://www.planespotters.net/photo/1987790/n?utm_source=api");
  expect(asked).toEqual(["hex/accd69"]);

  // No photo under its hex: its registration's
  await show({ nearest: "JBU2128", nearest_hex: "a7ad0d", nearest_reg: "N594JB" });
  await page.clock.fastForward(16000);
  await expect(by).toHaveText("Photo: Gerrit Griem, Planespotters.net");
  await expect(img).toHaveAttribute("src", "https://t.plnspttrs.net/1/1871733_280.jpg");
  await expect(page.locator("#flightPhotoOf")).toHaveText("JBU2128");

  // Back to the first plane: kept from before
  await show({ nearest: "DAL1011", nearest_hex: "accd69", nearest_reg: "N924DZ" });
  await page.clock.fastForward(16000);
  await expect(by).toHaveText("Photo: Jay Huang, Planespotters.net");
  expect(asked).toEqual(["hex/accd69", "hex/a7ad0d", "reg/N594JB"]);

  // No photo anywhere: nothing shows
  await show({ nearest: "N7QD", nearest_hex: "a9513e", nearest_reg: "N7QD" });
  await page.clock.fastForward(16000);
  await expect(fig).toBeHidden();
  await expect.poll(() => asked.slice(3)).toEqual(["hex/a9513e", "reg/N7QD"]);
  await page.clock.fastForward(16000);
  await expect(fig).toBeHidden();
  expect(asked.length).toBe(5);

  // No planes nearby: nothing either
  await show({ nearest: "DAL1011", nearest_hex: "accd69", nearest_reg: "N924DZ" });
  await page.clock.fastForward(16000);
  await expect(fig).toBeVisible();
  await show({ planes: 0 });
  await page.clock.fastForward(16000);
  await expect(fig).toBeHidden();
  expect(asked.length).toBe(5);
});

test("the Flight Tracker card asks Planespotters again a minute after it can't be reached", async ({ page, request }) => {
  const answers = { "hex/accd69": "down" };
  const asked = await routePhotos(page, answers);
  await reset(request, { flights: { ...NYC_PLANES, nearest: "DAL1011", nearest_hex: "accd69" } });
  await page.clock.install();
  await page.goto("/");
  const fig = page.locator("#flightPhoto");
  await expect.poll(() => asked).toEqual(["hex/accd69"]);
  await expect(fig).toBeHidden();
  answers["hex/accd69"] = spotted("1987790", "Jay Huang");
  await page.clock.fastForward(16000);
  await expect(fig).toBeHidden();
  expect(asked).toEqual(["hex/accd69"]);
  await page.clock.fastForward(60000);
  await expect(fig).toBeVisible();
  await expect(page.locator("#flightPhotoBy")).toHaveText("Photo: Jay Huang, Planespotters.net");
  expect(asked).toEqual(["hex/accd69", "hex/accd69"]);
});

test("a night time cleared in its field isn't posted", async ({ page, request }) => {
  await reset(request, { night: true });
  await page.goto("/");
  await expect(page.locator("#nightRows")).toBeVisible();
  await page.locator("#nightstart").fill("");
  await sleep(500);
  expect(await sets(request)).toEqual([]);
  await page.locator("#nightstart").fill("21:45");
  await expectSet(request, { nightstart: "21:45" });
});

// Without the expand hook, as an owner sees it
test.describe("cards that fold", () => {
  test.use({ expand: false });
  const card = (page, id) => page.locator("#" + id);
  const isOpen = (page, id) => card(page, id).evaluate((d) => d.open);
  const FOLDED = ["setupCard", "deviceCard"];

  test("Quick settings leads with power and brightness, which work as Home Assistant's entities", async ({ page, request }) => {
    await reset(request);
    await page.goto("/");
    const quick = page.locator("#quick");
    await expect(quick.getByRole("switch", { name: "Panel on" })).toBeChecked();
    await expect(quick.getByRole("slider", { name: "Brightness", exact: true })).toHaveValue("128");
    const off = page.waitForRequest((r) => r.method() === "POST" && r.url().endsWith("/switch/Power/turn_off"));
    await quick.getByRole("switch", { name: "Panel on" }).click();
    await off;
    await expect(card(page, "panelCard").getByRole("combobox", { name: "Clock size", exact: true })).toBeVisible();
  });

  test("Panel starts open, Setup and Device folded, and each stays as the viewer left it", async ({ page, request }) => {
    await reset(request);
    await page.goto("/");
    await expect(page.locator("#hostname")).not.toBeEmpty();
    for (const id of FOLDED) expect(await isOpen(page, id), id).toBe(false);
    expect(await isOpen(page, "panelCard")).toBe(true);
    await expect(page.locator("#dangerActions button", { hasText: "Reboot" })).toBeHidden();
    await expect(card(page, "deviceCard").locator("summary")).toContainText("Updates, Wi-Fi, diagnostics");
    // From the keyboard too
    await card(page, "deviceCard").locator("summary").focus();
    await page.keyboard.press("Enter");
    await expect(page.locator("#dangerActions button", { hasText: "Reboot" })).toBeVisible();
    await card(page, "panelCard").locator("summary").click();
    expect(await page.evaluate(() => JSON.parse(localStorage.getItem("gd.cards"))))
      .toEqual({ deviceCard: true, panelCard: false });
    await page.reload();
    await expect(page.locator("#hostname")).not.toBeEmpty();
    expect([await isOpen(page, "deviceCard"), await isOpen(page, "panelCard")]).toEqual([true, false]);
    // Folding a card posts nothing to the panel.
    expect(await sets(request)).toEqual([]);
  });

  test("with no storage the page works and each card starts the default way", async ({ page, request }) => {
    await page.addInitScript(() => {
      Object.defineProperty(window, "localStorage", { get() { throw new Error("blocked"); } });
    });
    await reset(request);
    await page.goto("/");
    await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
    await expect(page.locator("#hostname")).not.toBeEmpty();
    for (const id of FOLDED) expect(await isOpen(page, id), id).toBe(false);
    await card(page, "setupCard").locator("summary").click();
    await expect(page.locator("#panels")).toBeVisible();
    await page.reload();
    await expect(page.locator("#hostname")).not.toBeEmpty();
    expect(await isOpen(page, "setupCard")).toBe(false);
  });

  test("an update on offer opens Device, and a folded Device says an update, one that didn't take or a weak signal beside its name", async ({ page, request }) => {
    await page.setViewportSize({ width: 375, height: 800 });
    await reset(request, { autoupd: false, beta: true });
    const fw = { id: "update/Firmware", domain: "update", name: "Firmware", state: "UPDATE AVAILABLE", summary: "", release_url: "" };
    let entity = { ...fw, value: "2026.11.0-beta.812", current_version: "2026.10.2" };
    await page.route("**/update/Firmware*", (route) => route.fulfill({ json: entity }));
    const peek = card(page, "deviceCard").locator("summary .peek");
    const wide = () => page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
    await page.goto("/");
    // The card opens by itself, with Install in sight.
    await expect(page.locator("#fwInstall")).toBeVisible();
    expect(await isOpen(page, "deviceCard")).toBe(true);
    // Viewer-folded: the peek says Update available, stays folded
    await card(page, "deviceCard").locator("summary").click();
    await expect(page.locator("#fwInstall")).toBeHidden();
    await expect(peek).toBeVisible();
    await expect(peek).toHaveText("Update available: v2026.11.0-beta.812");
    await expect(peek).toHaveClass(/\balert\b/);
    expect(await wide()).toBeLessThanOrEqual(0);
    await page.reload();
    await expect(peek).toHaveText("Update available: v2026.11.0-beta.812");
    await sleep(500);
    expect(await isOpen(page, "deviceCard")).toBe(false);
    await expect(peek).toBeVisible();

    // A failed update opens it too, and says so
    await page.evaluate(() => localStorage.clear());
    entity = { ...fw, value: "2026.10.3", current_version: "2026.10.2" };
    await reset(request, { update_failed: "2026.10.3" });
    await page.reload();
    await expect(page.locator("#fwText")).toHaveText("The update to v2026.10.3 didn't take and the panel went back to v2026.10.2");
    await expect(page.locator("#fwInstall")).toBeVisible();
    await card(page, "deviceCard").locator("summary").click();
    await expect(peek).toHaveText("Update didn't take");
    await expect(peek).toBeVisible();

    // An older offer isn't an update: Device stays folded
    await page.evaluate(() => localStorage.clear());
    entity = { ...fw, value: "2026.10.2", current_version: "2026.11.0-beta.812" };
    await reset(request);
    await page.reload();
    await expect(page.locator("#fwText")).toHaveText("You're ahead of the latest release, v2026.11.0-beta.812");
    await sleep(500);
    expect(await isOpen(page, "deviceCard")).toBe(false);
    await expect(peek).toHaveText("Updates, Wi-Fi, diagnostics");
    await expect(peek).not.toHaveClass(/\balert\b/);

    // Weak signal shows in the peek; the card stays folded
    entity = { ...fw, state: "NO UPDATE", value: "2026.10.2", current_version: "2026.10.2" };
    await reset(request, { wifi: { rssi: -81, step: 300, hist: [-80, -81], weak: true, drops: 0, day: 0, causes: {} } });
    await page.reload();
    await expect(page.locator("#fwText")).toHaveText("You're up to date, v2026.10.2");
    await expect(peek).toHaveText("Weak signal");
    await expect(peek).toBeVisible();
    expect(await isOpen(page, "deviceCard")).toBe(false);
    // None of it is posted to the panel.
    expect(await sets(request)).toEqual([]);
  });

  test("the restart and reset buttons are together at the bottom of the Device card", async ({ page, request }) => {
    await reset(request);
    await page.goto("/");
    await card(page, "deviceCard").locator("summary").click();
    await expect(page.locator("#dangerActions button")).toHaveText(["Reboot", "Reset Wi-Fi", "Factory reset"]);
    await expect(page.locator("#actions button")).toHaveText(["Check for updates"]);
    expect(await page.evaluate(() => document.querySelector("#deviceCard").lastElementChild.id)).toBe("dangerActions");
  });

  test("nothing scrolls sideways on a 375 px phone, folded or with every card open", async ({ page, request }) => {
    await page.setViewportSize({ width: 375, height: 800 });
    const home = { ...NYC_PLANES, place: "New York, New York, United States", tails: [{ reg: "N123AB", live: false }] };
    for (const state of [{}, { panels: 2, rows: 2, flights: home }]) {
      await reset(request, state);
      await page.goto("/");
      await expect(page.locator("#hostname")).not.toBeEmpty();
      const wide = () => page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
      expect(await wide()).toBeLessThanOrEqual(0);
      const shut = await page.locator("details.card:not([hidden]):not([open])").evaluateAll((ds) => ds.map((d) => d.id));
      expect(shut.length).toBeGreaterThan(1);
      for (const id of shut) await page.locator("#" + id + " > summary").click();
      expect(await page.locator("details.card:not([hidden]):not([open])").count()).toBe(0);
      expect(await wide()).toBeLessThanOrEqual(0);
      await page.evaluate(() => localStorage.clear());
    }
  });
});

// ---- Map landmarks: the project site's files, from the browser -------------
const LAND_FS = require("fs");
const LAND_PATH = require("path");
const REPO = LAND_PATH.join(__dirname, "..", "..");
const SITE = /const SITE_URL = "([^"]+)"/.exec(LAND_FS.readFileSync(LAND_PATH.join(REPO, "firmware/web/app.js"), "utf8"))[1];
const LAND_URL = SITE + "/land/1/";
// A square as scripts/build_landmarks.py writes it
const tileBytes = ({ lat0, lon0, places = [], lines = [] }) => {
  const b = [];
  const u16 = (v) => b.push(v & 255, (v >> 8) & 255);
  const uv = (v) => { for (; v > 127; v >>>= 7) b.push((v & 127) | 128); b.push(v); };
  const g = (lat, lon) => {
    const x = Math.round((lon - lon0) * 4000), y = Math.round((lat - lat0) * 4000);
    if (x < 0 || x > 16000 || y < 0 || y > 16000) throw new Error(`${lat},${lon} is not in ${lat0}_${lon0}`);
    return [x, y];
  };
  b.push(71, 84, 1, 0);
  u16(lat0);
  u16(lon0);
  b.push(4, 0);
  u16(places.length);
  u16(lines.length);
  u16(0);
  for (const p of places) {
    g(p.lat, p.lon).forEach(u16);
    b.push(p.cls, p.pop || 100, p.name.length, ...Buffer.from(p.name, "ascii"));
  }
  for (const l of lines) {
    const q = l.pts.map(([la, lo]) => g(la, lo));
    b.push(l.kind);
    uv(q.length);
    q[0].forEach(u16);
    for (let i = 1; i < q.length; i++)
      for (const k of [0, 1]) { const d = q[i][k] - q[i - 1][k]; uv(d < 0 ? -2 * d - 1 : 2 * d); }
  }
  return Buffer.from(b);
};
// index.json listing these squares, rows from 88 S
const landIndex = (names) => {
  const bits = Buffer.alloc(495);
  for (const n of names) {
    const [a, o] = n.split("_").map(Number);
    const i = (a + 88) / 4 * 90 + (o + 180) / 4;
    bits[i >> 3] |= 1 << (i & 7);
  }
  return { format: 1, grid: 4, built: "2026-11-16", sources: {}, credit: "test", tiles: bits.toString("base64") };
};
// The squares app.js's landTiles asks for
const squaresAround = (lat, lon) => {
  const a = Math.floor(lat / 4) * 4, o = Math.floor(lon / 4) * 4, far = Math.min(85, Math.max(Math.abs(a), Math.abs(a + 4)));
  const dy = 250 / 111.32, dx = 250 / (111.32 * Math.cos(far * Math.PI / 180)), out = [];
  for (let r = Math.floor(Math.max(-85, a - dy) / 4); r <= Math.floor(Math.min(85, a + 4 + dy) / 4); r++)
    for (let c = Math.floor(Math.max(-180, o - dx) / 4); c <= Math.floor(Math.min(179.9999, o + 4 + dx) / 4); c++)
      out.push(r * 4 + "_" + c * 4);
  return out;
};
// tiles: name to bytes, or a route answer
const serveLand = async (page, tiles, { index } = {}) => {
  const asked = [];
  await page.route(LAND_URL + "**", (route) => {
    const name = route.request().url().slice(LAND_URL.length);
    asked.push(name);
    if (name === "index.json") return route.fulfill({ json: index || landIndex(Object.keys(tiles)) });
    const t = tiles[name.replace(/\.bin$/, "")];
    if (typeof t === "function") return t(route);
    return t ? route.fulfill({ body: t, contentType: "application/octet-stream" }) : route.fulfill({ status: 404, body: "" });
  });
  return asked;
};
// The committed files, from disk
const serveRealLand = async (page) => {
  const asked = [];
  await page.route(LAND_URL + "**", (route) => {
    const name = route.request().url().slice(LAND_URL.length);
    asked.push(name);
    const file = LAND_PATH.join(REPO, "docs/site/land/1", name);
    if (!/^[\w.-]+$/.test(name) || !LAND_FS.existsSync(file)) return route.fulfill({ status: 404, body: "" });
    return route.fulfill({ body: LAND_FS.readFileSync(file) });
  });
  return asked;
};
// Invented towns and lines in the home's own square
const landAround = (lat, lon, { places = 6, ways = 3, points = 12 } = {}) => {
  const lat0 = Math.floor(lat / 4) * 4, lon0 = Math.floor(lon / 4) * 4;
  const t = { lat0, lon0, places: [], lines: [] };
  for (let i = 0; i < places; i++)
    t.places.push({ lat: lat + Math.sin(i * 1.7) * 0.4, lon: lon + Math.cos(i * 1.3) * 0.5, cls: i % 3 ? 2 : 4,
                    pop: 160 - i, name: "Town " + String.fromCharCode(65 + (i % 26)) + (i >= 26 ? i : "") });
  for (const kind of [0, 1, 2])
    for (let w = 0; w < ways; w++)
      t.lines.push({ kind, pts: Array.from({ length: points }, (_, k) =>
        [lat - 0.45 + (0.9 * k) / (points - 1), lon + (w - ways / 2) * 0.15 + (k % 2 ? 0.04 : -0.04)]) });
  return { [lat0 + "_" + lon0]: tileBytes(t) };
};
const landPosts = async (request) =>
  (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/landmarks");
// The set as landmarks.h reads it
const landRead = (buf) => {
  const v = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
  const h = { magic: String.fromCharCode(buf[0], buf[1]), lat: v.getInt16(4, true), lon: v.getInt16(6, true),
              np: v.getUint16(8, true), nl: v.getUint16(10, true), npt: v.getUint16(12, true), reach: v.getUint16(14, true),
              places: [], kinds: [] };
  for (let i = 0; i < h.np; i++) {
    const at = 16 + 20 * i;
    h.places.push({ dlat: v.getInt16(at, true), dlon: v.getInt16(at + 2, true), cls: buf[at + 4],
                    name: String.fromCharCode(...buf.slice(at + 6, at + 6 + buf[at + 5])) });
  }
  for (let i = 0; i < h.nl; i++) h.kinds.push(buf[16 + 20 * h.np + 2 * i]);
  return h;
};
// The panel's posts, their bodies kept
const keepBodies = async (page) => {
  const bodies = [];
  await page.route("**/gameday/landmarks", async (route) => {
    bodies.push(route.request().postDataBuffer());
    await route.continue();
  });
  return bodies;
};
const CREDIT = "Map landmarks from Natural Earth and GeoNames (CC BY 4.0)";

test("setting a home reads its squares from the project site once and hands the set to the panel", async ({ page, request, baseURL }) => {
  await reset(request);
  await page.route("https://geocoding-api.open-meteo.com/**", (route) => route.fulfill({ json: BROOKLYN }));
  const tiles = { ...landAround(40.65, -73.95), "36_-76": tileBytes({ lat0: 36, lon0: -76 }), "44_-72": tileBytes({ lat0: 44, lon0: -72 }) };
  const asked = await serveLand(page, tiles);
  const away = [];
  page.on("request", (r) => {
    const u = r.url();
    // Team logos are images the page always shows
    const pageOwn = [baseURL, "https://geocoding-api.open-meteo.com/"];
    if (!pageOwn.some((h) => u.startsWith(h))) away.push(u);
  });
  const bodies = await keepBodies(page);
  await page.goto("/");
  await expect(page.locator("#flightMarks")).toBeHidden();
  await page.locator("#flightWhere").fill("Brooklyn");
  await page.locator("#flightFind").click();
  await page.locator("#flightPicks button").first().click();
  await expectSet(request, { flyhome: "40.6501,-73.9496", flyplace: "Brooklyn, New York, United States" });
  await expect.poll(() => landPosts(request)).toHaveLength(1);
  // The index, then each listed square near the rounded home
  expect(asked[0]).toBe("index.json");
  expect(asked.slice(1).sort()).toEqual(["36_-76.bin", "40_-76.bin", "44_-72.bin"]);
  for (const n of ["36_-76", "40_-76", "44_-72"]) expect(squaresAround(40.65, -73.95)).toContain(n);
  // Only squares leave the browser, never the home
  expect(away.length).toBe(asked.length);
  for (const u of away) expect(u).toMatch(new RegExp("^" + LAND_URL.replace(/[.]/g, "\\.") + "(index\\.json|-?\\d+_-?\\d+\\.bin)$"));
  const [post] = await landPosts(request);
  expect(post.type).toBe("application/octet-stream");
  expect(post.n).toBeLessThanOrEqual(8192);
  const h = landRead(bodies[0]);
  expect([h.magic, h.lat, h.lon, h.np, h.reach]).toEqual(["GL", 4065, -7395, 6, 250]);
  expect(bodies[0][2]).toBe(2);
  expect(new Set(h.kinds)).toEqual(new Set([0, 1, 2]));
  const st = await deviceState(request);
  expect([st.landmarks, st.landmarks_n, st.landmarks_saved]).toEqual(["ok", 6, true]);
  await expect(page.locator("#flightMarksSay")).toHaveText("Map landmarks added: 6 towns and cities.");
  await expect(page.locator("#flightMarksGo")).toBeHidden();
  await expect(page.locator("#flightMarks")).toContainText(CREDIT);
  const links = page.locator("#flightMarks a");
  await expect(links).toHaveCount(3);
  expect(await links.evaluateAll((as) => as.map((a) => [a.href, a.target, a.rel]))).toEqual([
    ["https://www.naturalearthdata.com/", "_blank", "noopener"],
    ["https://www.geonames.org/", "_blank", "noopener"],
    ["https://creativecommons.org/licenses/by/4.0/", "_blank", "noopener"]]);
  // The same home, and state polls, read nothing more
  const n = asked.length;
  await page.waitForResponse((r) => r.url().includes("/gameday/state"));
  await page.locator("#flightWhere").fill("40.6501, -73.9496");
  await page.locator("#flightFind").click();
  await sleep(1500);
  expect(asked).toHaveLength(n);
  await page.reload();
  await expect(page.locator("#flightMarksSay")).toHaveText("Map landmarks: 6 towns and cities.");
  await expect(page.locator("#flightMarksGo")).toBeHidden();
  await sleep(1000);
  expect(asked).toHaveLength(n);
  await page.locator("#flightClear").click();
  await expectSet(request, { flyhome: "none" });
  await expect(page.locator("#flightMarks")).toBeHidden();
});

test("typed coordinates read the squares around the rounded home", async ({ page, request }) => {
  await reset(request);
  const asked = await serveLand(page, landAround(38.05, -84.73));
  const bodies = await keepBodies(page);
  await page.goto("/");
  await page.locator("#flightWhere").fill("38.0512, -84.7349");
  await page.locator("#flightFind").click();
  await expect.poll(() => landPosts(request)).toHaveLength(1);
  expect(asked).toEqual(["index.json", "36_-88.bin"]);
  const h = landRead(bodies[0]);
  expect([h.lat, h.lon]).toEqual([3805, -8473]);
  await expect(page.locator("#flightMarksSay")).toHaveText("Map landmarks added: 6 towns and cities.");
});

test("every home in a square asks for the same squares", async ({ page, request }) => {
  await reset(request);
  const names = squaresAround(38.05, -84.73);
  expect(names).toHaveLength(9);
  const tiles = Object.fromEntries(names.map((n) => {
    const [a, o] = n.split("_").map(Number);
    return [n, tileBytes({ lat0: a, lon0: o })];
  }));
  const asked = await serveLand(page, tiles);
  await page.goto("/");
  const seen = [];
  for (const home of ["36.0100, -87.9900", "39.9900, -84.0100", "38.0512, -84.7349"]) {
    asked.length = 0;
    await page.locator("#flightWhere").fill(home);
    await page.locator("#flightFind").click();
    await expect.poll(() => asked.length).toBe(10);
    await expect(page.locator("#flightMarksSay")).toHaveText("There are no map landmarks for this area yet.");
    expect(asked).toHaveLength(10);
    seen.push(asked.slice().sort());
  }
  expect(seen[1]).toEqual(seen[0]);
  expect(seen[2]).toEqual(seen[0]);
  expect(seen[0]).toEqual(["index.json", ...names.map((n) => n + ".bin")].sort());
});

test("a square that won't load shows Try again, and Try again reads once more", async ({ page, request }) => {
  await reset(request, { flights: { home: "38.0512,-84.7349" } });
  const good = landAround(38.05, -84.73)["36_-88"];
  let how = "500";
  const asked = await serveLand(page, {
    "36_-88": (route) => (how === "ok" ? route.fulfill({ body: good })
      : how === "net" ? route.abort()
        : how === "magic" ? route.fulfill({ body: Buffer.concat([Buffer.from("GX"), good.subarray(2)]) })
          : route.fulfill({ status: Number(how), body: "" })),
  });
  await page.goto("/");
  // A home from before, without landmarks: nothing read until asked
  await expect(page.locator("#flightMarksSay")).toContainText("the flight radar beside the card can show nearby towns, roads and borders.");
  await expect(page.locator("#flightMarksGo")).toHaveText("Add landmarks");
  await expect(page.locator("#flightMarks")).toContainText(CREDIT);
  await sleep(1000);
  expect(asked).toEqual([]);
  for (const [i, bad] of ["500", "net", "magic"].entries()) {
    how = bad;
    await page.locator("#flightMarksGo").click();
    await expect(page.locator("#flightMarksSay")).toHaveText("Couldn't load map landmarks. The radar works without them.");
    await expect(page.locator("#flightMarksGo")).toHaveText("Try again");
    expect(asked).toHaveLength(2 * (i + 1));
  }
  expect(await landPosts(request)).toHaveLength(0);
  how = "ok";
  await page.locator("#flightMarksGo").click();
  await expect.poll(() => landPosts(request)).toHaveLength(1);
  expect(asked).toHaveLength(8);
  await expect(page.locator("#flightMarksSay")).toHaveText("Map landmarks added: 6 towns and cities.");

  // No index: the same
  await reset(request, { flights: { home: "38.0512,-84.7349" } });
  await page.unroute(LAND_URL + "**");
  await page.route(LAND_URL + "**", (route) => route.fulfill({ status: 404, body: "" }));
  await page.reload();
  await page.locator("#flightMarksGo").click();
  await expect(page.locator("#flightMarksGo")).toHaveText("Try again");
  expect(await landPosts(request)).toHaveLength(0);
});

test("a home with no squares says there are no landmarks there yet", async ({ page, request }) => {
  await reset(request, { flights: { home: "30.0000,-140.0000" } });
  const asked = await serveLand(page, landAround(38.05, -84.73));
  await page.goto("/");
  await page.locator("#flightMarksGo").click();
  await expect(page.locator("#flightMarksSay")).toHaveText("There are no map landmarks for this area yet.");
  await expect(page.locator("#flightMarksGo")).toBeHidden();
  expect(asked).toEqual(["index.json"]);
  expect(await landPosts(request)).toHaveLength(0);
  // Squares with nothing in reach: the same
  await reset(request, { flights: { home: "38.0512,-84.7349" } });
  await page.unroute(LAND_URL + "**");
  await serveLand(page, { "36_-88": tileBytes({ lat0: 36, lon0: -88, places: [{ lat: 36.1, lon: -87.9, cls: 1, name: "Far" }] }) });
  await page.reload();
  await page.locator("#flightMarksGo").click();
  await expect(page.locator("#flightMarksSay")).toHaveText("There are no map landmarks for this area yet.");
  expect(await landPosts(request)).toHaveLength(0);
});

test("the set joins lines across squares, keeps the panel's caps, cleans names and drops what is out of reach", async ({ page, request }) => {
  // A home near the corner of four squares
  await reset(request, { flights: { home: "44.1000,4.1000" }, land_set: { lat: 100, lon: 100 } });
  const kmLon = 111.32 * Math.cos(44.1 * Math.PI / 180);
  const P = (lat, lon, cls, name, pop) => ({ lat, lon, cls, name, pop });
  const ne = { lat0: 44, lon0: 4, lines: [], places: [
    P(44.15, 4.15, 4, "Saint-Genevieve", 150), P(44.2, 4.3, 2, "Mount Pleasant"), P(44.25, 4.2, 2, "Fort Collins"),
    P(44.3, 4.35, 4, "Tokyo", 145), P(44.35, 4.1, 2, "North Platte"), P(44.4, 4.4, 2, "Coeur d'Alene"),
    P(47.5, 7.9, 4, "Faraway", 160), P(44.2, 4.1, 1, "Nearby"), P(44.6, 4.1, 1, "Outer"),
    P(44.151, 4.151, 2, "Saint-Genevieve"), P(44.45, 4.45, 3, "Colorado Springs", 140),
    P(44.5, 4.2, 2, "West Palm Beach Gardens"), P(44.55, 4.3, 2, "Llanfairpwllgwyngyll"), P(44.6, 4.6, 2, "Key West"),
    P(44.12, 4.62, 2, "Southend-on-Sea"), P(44.14, 4.64, 2, "Kingston upon Hull"), P(44.16, 4.66, 2, "Castle Pines North"),
    P(44.18, 4.68, 2, "North Miami Beach")] };
  // One road through four squares, cut at their edges
  const sw = { lat0: 40, lon0: 0, places: [], lines: [{ kind: 2, pts: [[43.9, 3.95], [44, 3.95]] }] };
  const nw = { lat0: 44, lon0: 0, places: [], lines: [{ kind: 2, pts: [[44, 3.95], [44.05, 3.95], [44.05, 4]] }] };
  ne.lines.push({ kind: 2, pts: [[44.05, 4], [44.05, 4.1], [44, 4.1]] });
  const se = { lat0: 40, lon0: 4, places: [], lines: [{ kind: 2, pts: [[44, 4.1], [43.9, 4.1]] }] };
  // A dual carriageway: two roads 100 m apart
  for (const off of [0, 0.1])
    ne.lines.push({ kind: 2, pts: Array.from({ length: 30 }, (_, k) => [44.2 + k * 0.01 + (k % 3) * 0.002, 4.5 + off / kmLon]) });
  const tiles = {};
  for (const t of [sw, nw, ne, se]) tiles[t.lat0 + "_" + t.lon0] = tileBytes(t);
  const asked = await serveLand(page, tiles);
  const bodies = await keepBodies(page);
  await page.goto("/");
  await expect(page.locator("#flightMarksGo")).toHaveText("Add landmarks");
  await page.locator("#flightMarksGo").click();
  await expect.poll(() => landPosts(request)).toHaveLength(1);
  expect(asked.slice(1).sort()).toEqual(["40_0.bin", "40_4.bin", "44_0.bin", "44_4.bin"]);
  const h = landRead(bodies[0]);
  expect([h.magic, h.lat, h.lon]).toEqual(["GL", 4410, 410]);
  // A name too long after shortening is left out, never cut
  expect(h.places.map((p) => p.name).sort()).toEqual(
    ["COEUR D'ALENE", "COLORADO SPGS", "FORT COLLINS", "KEY WEST", "MOUNT PLEASANT", "NORTH PLATTE", "NEARBY",
     "N MIAMI BCH", "ST-GENEVIEVE", "TOKYO"].sort());
  expect(h.places.find((p) => p.name === "ST-GENEVIEVE").cls).toBe(4);
  expect(h.places.find((p) => p.name === "NEARBY").cls).toBe(1);
  // The road rejoined, one carriageway kept
  expect(h.kinds).toEqual([2, 2]);
  expect((await deviceState(request)).landmarks).toBe("ok");

  // Far too much: the caps hold
  await reset(request, { flights: { home: "44.1000,4.1000" } });
  await page.unroute(LAND_URL + "**");
  const dense = { lat0: 44, lon0: 4, places: [], lines: [] };
  for (let i = 0; i < 3000; i++)
    dense.places.push(P(44 + (i % 60) * 0.025, 4 + Math.floor(i / 60) * 0.04, 1 + (i % 4), "Place " + i, 100 + (i % 50)));
  for (let w = 0; w < 300; w++)
    dense.lines.push({ kind: w % 3, pts: Array.from({ length: 60 }, (_, k) =>
      [44.01 + k * 0.02, 4.02 + w * 0.01 + (k % 2 ? 0.03 : 0)]) });
  await serveLand(page, { "44_4": tileBytes(dense) });
  await page.reload();
  await page.locator("#flightMarksGo").click();
  // The reset emptied the log
  await expect.poll(() => landPosts(request)).toHaveLength(1);
  const big = landRead(bodies[1]);
  expect(bodies[1].length).toBeLessThanOrEqual(8192);
  expect(big.np).toBe(64);
  expect(big.nl).toBeLessThanOrEqual(200);
  expect(big.npt).toBeLessThanOrEqual(1600);
  expect(big.npt).toBeGreaterThan(1000);
  // Each kind gets a share; coast never crowds out
  for (const kd of [0, 1, 2]) expect(big.kinds.filter((k) => k === kd).length).toBeGreaterThanOrEqual(5);
  for (const p of big.places) expect(p.name).toMatch(/^[A-Z0-9](?:[A-Z0-9 .'-]{0,12}[A-Z0-9])?$/);
  expect((await deviceState(request)).landmarks).toBe("ok");
});

test("a panel whose home moved on answers 409, and the page shows no error", async ({ page, request }) => {
  await reset(request, { flights: { home: "38.0512,-84.7349" } });
  await serveLand(page, landAround(38.05, -84.73));
  let n = 0;
  await page.route("**/gameday/landmarks", (route) => { n++; return route.fulfill({ status: 409, json: { error: "home changed" } }); });
  await page.goto("/");
  await page.locator("#flightMarksGo").click();
  await expect.poll(() => n, { timeout: 8000 }).toBe(2);
  await sleep(500);
  await expect(page.locator("#flightMarksSay")).toContainText("On four panels in a row or two rows of two");
  await expect(page.locator("#flightMarksGo")).toHaveText("Add landmarks");
});

test("the project's own landmark files build sets the panel takes", async ({ page, request }) => {
  const asked = await serveRealLand(page);
  const bodies = await keepBodies(page);
  const homes = [["versailles", "38.0512,-84.7349"], ["miami", "25.7617,-80.1918"], ["toronto", "43.6532,-79.3832"],
                 ["london", "51.5072,-0.1276"], ["sydney", "-33.8688,151.2093"]];
  const sets = {};
  for (const [name, home] of homes) {
    await reset(request, { flights: { home } });
    await page.goto("/");
    await page.locator("#flightMarksGo").click();
    await expect.poll(() => landPosts(request)).toHaveLength(1);
    expect((await deviceState(request)).landmarks).toBe("ok");
    sets[name] = landRead(bodies[bodies.length - 1]);
    sets[name].bytes = bodies[bodies.length - 1];
    expect(sets[name].np).toBeGreaterThan(30);
  }
  const names = sets.versailles.places.map((p) => p.name);
  for (const town of ["LEXINGTON", "FRANKFORT", "LOUISVILLE"]) expect(names).toContain(town);
  expect(sets.versailles.kinds).toContain(0);
  expect(sets.versailles.kinds).toContain(2);
  expect(sets.miami.kinds).toContain(1);
  expect(sets.toronto.kinds).toContain(1);
  // The host tests read this set (tests/test_landmarks.cpp)
  const fixture = LAND_PATH.join(REPO, "tests/fixtures/land_versailles.bin");
  if (process.env.UPDATE_LAND_FIXTURE === "1") LAND_FS.writeFileSync(fixture, sets.versailles.bytes);
  expect(Buffer.compare(sets.versailles.bytes, LAND_FS.readFileSync(fixture))).toBe(0);
  // Open ocean has no squares
  await reset(request, { flights: { home: "30.0000,-140.0000" } });
  asked.length = 0;
  await page.goto("/");
  await page.locator("#flightMarksGo").click();
  await expect(page.locator("#flightMarksSay")).toHaveText("There are no map landmarks for this area yet.");
  expect(asked).toEqual(["index.json"]);
});

// ---- Pulse Arcade -----------------------------------------------------------
const arcadePosts = async (request) =>
  (await (await request.get("/_log")).json()).filter((p) => p.path === "/gameday/action" && p.q.do === "arcade");

test("the arcade start shows only on a build that has the arcade", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#arcadeRow")).toBeVisible();
  await expect(page.locator("#arcadeGo")).toHaveText("Start");
  await expect(page.locator("#arcadeGo")).toBeEnabled();
  // scoreboard75 and the bar build send no "arcade"
  await reset(request, { arcade: null });
  await page.reload();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
  await expect(page.locator("#arcadeRow")).toBeHidden();
  // Started from Home Assistant: no second press here
  await reset(request, { arcade: 1 });
  await page.reload();
  await expect(page.locator("#arcadeGo")).toHaveText("Starting");
  await expect(page.locator("#arcadeGo")).toBeDisabled();
});

test("cancelling the arcade start posts nothing", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#ip")).toHaveText("10.10.10.97");
  let asked = "";
  page.once("dialog", (d) => { asked = d.message(); d.dismiss(); });
  await page.locator("#arcadeGo").click();
  expect(asked).toContain("leaves Apollo Pulse");
  expect(asked).toContain("hold View or Share on the Xbox controller for 2 seconds");
  expect(asked).toContain("downloads about 5 MB and can take a minute");
  expect(asked).toContain("Note the panel's address first: 10.10.10.97.");
  await sleep(300);
  expect(await arcadePosts(request)).toEqual([]);
  await expect(page.locator("#arcadeGo")).toBeEnabled();
  await expect(page.locator("#gone")).toBeHidden();
});

test("the arcade starts once, says so, and the page comes back with Pulse", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  page.once("dialog", (d) => d.accept());
  await page.locator("#arcadeGo").click();
  await expect.poll(async () => (await arcadePosts(request)).length).toBe(1);
  await expect(page.locator("#arcadeGo")).toBeDisabled();
  await expect(page.locator("#arcadeGo")).toHaveText("Starting");
  await expect(page.locator("#gone")).toContainText("Starting the arcade");
  await page.locator("#arcadeGo").click({ force: true });
  await sleep(300);
  expect((await arcadePosts(request)).length).toBe(1);
  // The panel restarts into the arcade
  await reset(request, { arcade: 1 }, ["down"]);
  await expect(page.locator("#gone")).toContainText("The panel is running the arcade", { timeout: 10000 });
  await expect(page.locator("#gone")).toContainText("http://10.10.10.97/arcade/back");
  // Pulse is back: the page reloads
  await reset(request);
  await expect(page.locator("#gone")).toBeHidden({ timeout: 15000 });
  await expect(page.locator("#arcadeGo")).toHaveText("Start");
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
});

test("a start already running elsewhere keeps the button waiting", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  await expect(page.locator("#arcadeGo")).toBeEnabled();
  // Home Assistant pressed it; the page hasn't seen it yet
  await reset(request, { arcade: 1 });
  page.once("dialog", (d) => d.accept());
  await page.locator("#arcadeGo").click();
  await expect(page.locator("#toast")).toHaveText("The arcade is already starting");
  await expect(page.locator("#arcadeGo")).toBeDisabled();
  await expect(page.locator("#arcadeGo")).toHaveText("Starting");
  await expect(page.locator("#gone")).toContainText("Starting the arcade");
  await reset(request, { arcade: 1 }, ["down"]);
  await expect(page.locator("#gone")).toContainText("The panel is running the arcade", { timeout: 10000 });
});

test("an arcade download that fails leaves the page on Pulse", async ({ page, request }) => {
  await reset(request);
  await page.goto("/");
  page.once("dialog", (d) => d.accept());
  await page.locator("#arcadeGo").click();
  await expect(page.locator("#gone")).toContainText("Starting the arcade");
  // Pulse ran on and the start ended
  await reset(request, { arcade: 0 });
  await expect(page.locator("#toast")).toHaveText(/The arcade didn't start/, { timeout: 10000 });
  await expect(page.locator("#gone")).toBeHidden();
  await expect(page.locator("#arcadeGo")).toBeEnabled();
  await expect(page.locator("#conn")).toHaveClass(/\bon\b/);
});

test("a refused arcade start says why and lets the page go on", async ({ page, request }) => {
  await request.post("/_reset", { data: { arcade_refuse: "updating" } });
  await page.goto("/");
  page.once("dialog", (d) => d.accept());
  await page.locator("#arcadeGo").click();
  await expect(page.locator("#toast")).toHaveText("Not now: a Pulse update is installing. Try again in a few minutes.");
  await expect(page.locator("#arcadeGo")).toBeEnabled();
  await expect(page.locator("#gone")).toBeHidden();
  await request.post("/_reset", { data: { arcade_refuse: "unconfirmed" } });
  page.once("dialog", (d) => d.accept());
  await page.locator("#arcadeGo").click();
  await expect(page.locator("#toast")).toHaveText("Not now: Pulse just updated. Try again in a few minutes.");
});

test("airport weather: only with no planes nearby, or a turn in every round", async ({ page, request }) => {
  const flights = { home: "48.1374,11.5755", status: "ok", source: "fr24", planes: 3 };
  await reset(request, { flights });
  await page.goto("/");
  const sel = page.locator("#flightWxSec");
  await expect(sel).toHaveValue("0");
  await expect(sel.locator("option:checked")).toHaveText("If no planes");
  await sel.selectOption("15");
  await expect.poll(async () => (await deviceState(request)).flights.wxsec).toBe(15);
  await page.reload();
  await expect(sel).toHaveValue("15");
  await sel.selectOption("0");
  await expect.poll(async () => (await deviceState(request)).flights.wxsec).toBe(0);
});
