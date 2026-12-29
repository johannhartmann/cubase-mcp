# SPDX-License-Identifier: Apache-2.0
"""Check the generated guide, or the public guide when given its base URL."""
from collections import Counter
import hashlib
from html.parser import HTMLParser
import json
from pathlib import Path
import subprocess
import sys
import time

REPO = "https://github.com/johannhartmann/cubase-mcp"
FILES = {"windows": "CubaseMCP-windows-x64-Setup.exe", "arm": "CubaseMCP-windows-arm64-Setup.exe",
         "mac": "CubaseMCP-macos-arm64.pkg"}
PAGES = ("index", "windows", "mac", "ideas", "catalog", "help", "diagnosis", "report")
BUTTONS = {"index": list(FILES), "windows": ["windows", "arm"], "mac": ["mac"]}


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.links = []
        self.anchor = None

    def handle_starttag(self, tag, attrs):
        if tag == "a":
            self.anchor = dict(attrs), []

    def handle_data(self, data):
        if self.anchor:
            self.anchor[1].append(data)

    def handle_endtag(self, tag):
        if tag == "a" and self.anchor:
            self.links.append(self.anchor)
            self.anchor = None


def check_page(html, slug, lang, tag, assets):
    page = Links()
    page.feed(html)
    buttons = []
    versions = []
    for attrs, text in page.links:
        url = attrs.get("href", "")
        classes = attrs.get("class", "").split()
        if "/releases/tag/" in url:
            versions.append((url, "".join(text)))
        if "download" not in classes and "/download/" not in url and not url.endswith((".pkg", ".exe")):
            continue
        platform, = set(classes).intersection(FILES)
        name = FILES[platform]
        size = f'{assets[name]["size"] / 1_000_000:.1f} MB'
        if lang == "-de":
            size = size.replace(".", ",")
        if url != f"{REPO}/releases/latest/download/{name}" or not "".join(text).endswith(" · " + size):
            raise ValueError(f"{slug}{lang}: wrong link or size for {name}: {url}")
        buttons.append(platform)
    if versions != [(f"{REPO}/releases/tag/{tag}", "Version " + tag[1:])]:
        raise ValueError(f"{slug}{lang}: expected {tag}, found {versions}")
    if Counter(buttons) != Counter(BUTTONS.get(slug, [])):
        raise ValueError(f"{slug}{lang}: unexpected download buttons {buttons}")
    return len(buttons)


def fetch(url, *args):
    return subprocess.check_output(["curl", "-fsS", "--proto", "=https", "--max-time", "90",
                                    "--retry", "2", *args, url])


def verify(base, release):
    tag = release["tagName"]
    assets = {a["name"]: a for a in release["assets"]}
    count = 0
    for slug in PAGES:
        for lang in ("", "-de"):
            name = slug + lang + ".html"
            if base:
                html = fetch(base.rstrip("/") + "/" + name + "?release=" + tag).decode()
            else:
                html = (Path("build/public") / name).read_text(encoding="utf-8")
            count += check_page(html, slug, lang, tag, assets)
    print(f"{tag}: checked {count} download buttons in {len(PAGES) * 2} pages")
    for name in FILES.values():
        url = f"{REPO}/releases/latest/download/{name}"
        target = fetch(url, "-I", "-o", "/dev/null", "-w", "%{redirect_url}").decode()
        if target != f"{REPO}/releases/download/{tag}/{name}":
            raise ValueError(f"Unexpected release target for {name}")
        data = fetch(url, "-L")
        digest = "sha256:" + hashlib.sha256(data).hexdigest()
        if len(data) != assets[name]["size"] or digest != assets[name]["digest"]:
            raise ValueError(f"Unexpected download for {name}")
        print(target, len(data), digest)


if __name__ == "__main__":
    release = json.loads(Path("build/guide/release.json").read_text())
    base = sys.argv[1] if len(sys.argv) > 1 else None
    # Pages may still serve the preceding deployment for a short time.
    retries = 10 if base else 0
    for attempt in range(retries + 1):
        try:
            verify(base, release)
            break
        except (ValueError, subprocess.CalledProcessError) as error:
            if attempt == retries:
                raise
            print(error, flush=True)
            time.sleep(15)
