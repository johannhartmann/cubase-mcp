// SPDX-License-Identifier: Apache-2.0
import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright-core";

const origin = "http://127.0.0.1";
const root = new URL("../../build/public/", import.meta.url);
const browser = await chromium.launch({ channel: "chrome" });
try {
  for (const width of [375, 1280]) {
    const page = await browser.newPage({ viewport: { width, height: 850 } });
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.route("**/*", route => {
      const url = new URL(route.request().url());
      if (url.origin !== origin || !/^\/[a-zA-Z0-9._-]+$/.test(url.pathname))
        return route.abort();
      return route.fulfill({ path: fileURLToPath(new URL(url.pathname.slice(1), root)) });
    });
    const address = name => origin + "/" + name + ".html";
    async function checkLayout() {
      assert.equal(await page.locator("html").getAttribute("lang"), "en");
      assert.equal(await page.locator('a[href*="-de.html"], img[src*="-de."], .lang').count(), 0);
      const overflow = await page.evaluate(async () => {
        await Promise.all([...document.images].map(img => {
          img.loading = "eager";
          return img.decode();
        }));
        return document.documentElement.scrollWidth - document.documentElement.clientWidth;
      });
      assert.ok(overflow <= 1, page.url() + " overflows at " + page.viewportSize().width);
    }
    await page.goto(address("index"));
    await checkLayout();
    await page.locator('.hero a[href="changelog.html"]').click();
    await page.waitForURL(address("changelog"));
    await checkLayout();
    if (width === 375) {
      await page.setViewportSize({ width: 320, height: 800 });
      await checkLayout();
      await page.setViewportSize({ width, height: 850 });
    }
    assert.equal(await page.locator('nav [aria-current="page"]').innerText(), "What’s new");
    for (const v of ["1.0.6", "1.0.5", "1.0.4"]) {
      await page.locator(`a[href="#v${v}"]`).click();
      await page.waitForURL(address("changelog") + "#v" + v);
      const section = page.locator(`section[id="v${v}"]`);
      assert.deepEqual(await section.locator("h3").allTextContents(), ["New and changed", "Fixed"]);
      assert.ok(await section.locator("li").count() >= 2);
    }
    await page.locator('.changelog a[href="index.html"]').click();
    await page.waitForURL(address("index"));
    const mac = page.locator(".download.mac");
    // Exercise the real setup link without fetching an installer.
    await mac.evaluate(a => a.addEventListener("click", e => e.preventDefault(), { once: true }));
    await mac.click();
    await page.locator("#follow a").click();
    await page.waitForURL(address("mac"));
    await checkLayout();
    for (const platform of ["mac", "windows"]) {
      await page.goto(address(platform));
      await checkLayout();
      assert.ok(await page.locator('#editor img[src="project-editor.png"]').isVisible());
      assert.ok(await page.locator('.zone-guide').isVisible());
      assert.match(await page.locator("#editor").innerText(), /Pause AI/);
    }
    await page.goto(origin + "/help-de.html#selection");
    await page.waitForURL(address("help") + "#selection");
    await page.locator("details#selection[open]").waitFor();
    await checkLayout();
    for (const name of ["report", "diagnosis", "ideas"]) {
      await page.goto(address(name));
      await checkLayout();
    }
    await page.locator('a[href="catalog.html#find_tracks"]').click();
    await page.waitForURL(address("catalog") + "#find_tracks");
    const filter = page.locator("#filter input");
    for (const tool of ["find_tracks", "find_events", "set_selection", "project_view",
                       "trace_signal", "adjust_levels", "manage_inserts"]) {
      await filter.fill(tool);
      const row = page.locator("#" + tool);
      assert.ok(await row.isVisible(), tool);
      assert.equal(await row.locator("a").getAttribute("href"),
        "https://github.com/johannhartmann/cubase-mcp/blob/main/docs/tools.md#" + tool);
    }
    await filter.fill("project summary");
    assert.ok(await page.locator("#project_summary").isVisible());
    await filter.fill("zzznomatches");
    assert.equal(await page.locator("[data-kind]:visible").count(), 0);
    await filter.clear();
    assert.ok(await page.locator("#project_summary").isVisible());
    await checkLayout();
    assert.deepEqual(errors, []);
    await page.close();
    console.log("OK", width);
  }
} finally {
  await browser.close();
}
