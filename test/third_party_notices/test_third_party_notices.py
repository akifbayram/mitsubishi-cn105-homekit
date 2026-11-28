#!/usr/bin/env python3
"""THIRD_PARTY_NOTICES.txt is the one copy of the license notices: the build
renders it into the /licenses page and the release attaches it. Nothing else
reads it, so a dependency added without a notice, or a notice text mangled on
its way into the page, would ship without anything failing.
"""
import contextlib
import gzip
import html
import io
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import embed_html_idf as embed  # noqa: E402

checks = 0


def check(ok, label):
    global checks
    checks += 1
    if not ok:
        sys.exit(f"FAIL: {label}")


entries = embed.parse_notices((ROOT / "THIRD_PARTY_NOTICES.txt").read_text(encoding="utf-8"))
names = [e["name"] for e in entries]
by_name = {e["name"]: e for e in entries}

# ── The file itself ──────────────────────────────────────────────────────────
check(len(names) == len(set(names)), "entry names are unique")
for e in entries:
    check(e["body"].strip(), f"{e['name']}: has notice text")
    check(e["license"] or e["name"] == "Acknowledgments", f"{e['name']}: names its license")

# Every managed component the lock resolves must have an entry. "idf" is the
# framework itself, covered by the ESP-IDF entry.
lock = (ROOT / "dependencies.lock").read_text()
components = re.findall(r"^  ([\w./-]+):$", lock, re.MULTILINE)
check("idf" in components and len(components) > 1, "dependencies.lock lists components")
for component in components:
    wanted = "ESP-IDF" if component == "idf" else component.split("/")[-1]
    check(wanted in names, f"{component} from dependencies.lock has an entry named {wanted}")

# Code that is vendored or pulled in as a submodule, not through the lock.
check((ROOT / "main/sl2_monocypher").is_dir() and "Monocypher" in names, "vendored Monocypher has an entry")
check("esp-homekit-sdk" in (ROOT / ".gitmodules").read_text() and "ESP HomeKit SDK" in names,
      "the esp-homekit-sdk submodule has an entry")

# The firmware's own license, verbatim up to LICENSE's third-party summary.
own = (ROOT / "LICENSE").read_text().split("=" * 80)[0].strip()
check(own.startswith("MIT License") and by_name["This firmware"]["body"] == own,
      "This firmware carries the repository's MIT text")

# Entries that only reference the Apache text need the text to be there.
apache = by_name.get("Apache License 2.0", {}).get("body", "")
check("TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION" in apache
      and "END OF TERMS AND CONDITIONS" in apache, "the Apache License 2.0 text is included in full")
check(sum(e["license"] == "Apache-2.0" for e in entries) >= 5, "Apache-2.0 components are listed")

# ── The page the firmware serves ─────────────────────────────────────────────
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp) / "licenses.html.gz"
    with contextlib.redirect_stdout(io.StringIO()):
        embed.embed(str(ROOT / "web/licenses.html"), str(out),
                    {"BRAND_NAME": "Serin", "FW_VERSION": "1.2.3", "BRAND_THEME_COLOR": "#1a73e8"})
    page = gzip.decompress(out.read_bytes()).decode("utf-8")

check("{{" not in page, "no placeholder is left in the page")
rows = re.findall(r'<details class="lic"><summary>.*?<span class="lic-name">(.*?)</span>.*?'
                  r"<pre>(.*?)</pre></div></details>", page, re.DOTALL)
check([html.unescape(name) for name, _ in rows] == names, "the page lists every entry, in order")
for (_, text), e in zip(rows, entries):
    # Minifying or escaping must not change a notice: compare byte for byte.
    check(html.unescape(text) == e["body"], f"{e['name']}: notice text reaches the page verbatim")
    check("<" not in text and ">" not in text, f"{e['name']}: notice text is escaped")
check('href="/"' in page, "the page links back to the main UI")

# ── Reachability ─────────────────────────────────────────────────────────────
check('href="/licenses"' in (ROOT / "web/index.html").read_text(encoding="utf-8"),
      "the main UI links to /licenses")
server = (ROOT / "main/web_server.cpp").read_text()
check(re.search(r'\.uri = "/licenses", \.method = HTTP_GET, \.handler = handleLicenses', server),
      "the firmware registers GET /licenses")

print(f"third_party_notices: all {checks} checks passed")
