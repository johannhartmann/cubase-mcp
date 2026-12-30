// SPDX-License-Identifier: Apache-2.0
import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright-core";

const origin = "http://127.0.0.1";
const root = new URL("../../build/public/", import.meta.url);
const browser = await chromium.launch({ channel: "chrome" });
try {
  for (const language of ["de", "en"]) {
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
      const address = name => origin + "/" + name + (language === "de" ? "-de" : "") + ".html";
      async function checkLayout() {
        assert.equal(await page.locator("html").getAttribute("lang"), language);
        const overflow = await page.evaluate(async () => {
          await Promise.all([...document.images].map(img => {
            img.loading = "eager";
            return img.decode();
          }));
          return document.documentElement.scrollWidth - document.documentElement.clientWidth;
        });
        assert.ok(overflow <= 1, page.url() + " overflows at " + width);
      }
      await page.goto(address("index"));
      await checkLayout();
      const mac = page.locator(".download.mac");
      // Exercise the real setup link without fetching an installer.
      await mac.evaluate(a => a.addEventListener("click", e => e.preventDefault(), { once: true }));
      await mac.click();
      await page.locator("#follow a").click();
      await page.waitForURL(address("mac"));
      await checkLayout();
      assert.ok(await page.locator('#editor img[src="cubase-editor.jpg"]').isVisible());
      assert.ok(await page.locator('#editor a[href="cubase-zone.jpg"]').isVisible());
      assert.match(await page.locator("#editor").innerText(), language === "de" ? /KI pausieren/ : /Pause AI/);
      await page.goto(address("help") + "#old-name");
      await page.locator("details#old-name[open]").waitFor();
      await checkLayout();
      await page.goto(address("catalog"));
      const filter = page.locator("#filter input");
      await filter.fill("project summary");
      assert.ok(await page.locator("#project_summary").isVisible());
      await filter.fill("zzznomatches");
      assert.equal(await page.locator("[data-kind]:visible").count(), 0);
      await filter.clear();
      assert.ok(await page.locator("#project_summary").isVisible());
      await checkLayout();
      assert.deepEqual(errors, []);
      await page.close();
      console.log("OK", language, width);
    }
  }
} finally {
  await browser.close();
}
