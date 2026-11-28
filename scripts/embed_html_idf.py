#!/usr/bin/env python3
"""Gzip an HTML file with {{BRAND_*}} template substitution for ESP-IDF CMake builds.

Usage:
    python3 embed_html_idf.py --input <html_file> --output <gz_file> \
        [--brand-name X] [--brand-ap-prefix X] [--brand-ap-password X] \
        [--brand-model X] [--brand-theme-color X] [--fw-version X] \
        [--board-fw-id X] [--update-versions-url X] [--notices X]
"""

import argparse
import gzip
import html
import os
import re
import sys

# THIRD_PARTY_NOTICES.txt layout, written by scripts/gen_third_party_notices.py:
# a preamble, then one entry per NOTICE_RULE line. An entry is its name, optional
# "Key: value" lines, a NOTICE_BODY_RULE line and the verbatim notice text.
NOTICE_RULE = "=" * 80
NOTICE_BODY_RULE = "-" * 80
DEFAULT_NOTICES = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "THIRD_PARTY_NOTICES.txt",
)


def parse_notices(text: str) -> list:
    """Entries of a notices file as dicts: name, license, source, body."""
    entries = []
    for chunk in text.split("\n" + NOTICE_RULE + "\n")[1:]:
        head, sep, body = chunk.partition("\n" + NOTICE_BODY_RULE + "\n")
        lines = head.split("\n")
        if not sep or not lines[0].strip() or not body.strip():
            raise ValueError(f"malformed notices entry: {head[:60]!r}")
        meta = dict(line.split(": ", 1) for line in lines[1:])
        entries.append({
            "name": lines[0],
            "license": meta.get("License", ""),
            "source": meta.get("Source", ""),
            "body": body.strip("\n"),
        })
    if not entries:
        raise ValueError("notices file has no entries")
    return entries


def render_notices_html(entries: list) -> str:
    """One collapsed <details> row per entry; the notice text stays verbatim."""
    out = []
    for e in entries:
        tag = f'<span class="lic-tag">{html.escape(e["license"])}</span>' if e["license"] else ""
        src = (
            f'<a class="lic-src" href="{html.escape(e["source"])}" target="_blank" rel="noopener">'
            f'{html.escape(e["source"])}</a>'
            if e["source"] else ""
        )
        out.append(
            '<details class="lic"><summary>'
            f'<span class="lic-main"><span class="lic-name">{html.escape(e["name"])}</span>{tag}</span>'
            '<svg class="chev" aria-hidden="true"><use href="#icChev"/></svg>'
            f'</summary><div class="lic-body">{src}<pre>{html.escape(e["body"], quote=False)}</pre></div></details>'
        )
    return "".join(out)


def _minify_css(css: str) -> str:
    """Remove comments, collapse whitespace, strip unnecessary chars."""
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.DOTALL)
    css = re.sub(r"\s+", " ", css)
    css = re.sub(r"\s*([{}:;,>~+])\s*", r"\1", css)
    css = re.sub(r";\s*}", "}", css)
    return css.strip()


def _minify_js(js: str) -> str:
    """Strip leading whitespace, blank lines, and line comments."""
    out = []
    for line in js.split("\n"):
        s = line.strip()
        if not s:
            continue
        # Remove full-line // comments (but not URLs like http://)
        if re.match(r"^//(?!/)", s):
            continue
        out.append(s)
    return "\n".join(out)


def _minify_html(html: str) -> str:
    """Minify inline CSS/JS and collapse inter-tag whitespace."""
    html = re.sub(
        r"<style>(.*?)</style>",
        lambda m: "<style>" + _minify_css(m.group(1)) + "</style>",
        html,
        flags=re.DOTALL,
    )
    html = re.sub(
        r"<script>(.*?)</script>",
        lambda m: "<script>" + _minify_js(m.group(1)) + "</script>",
        html,
        flags=re.DOTALL,
    )
    html = re.sub(r">\s+<", "><", html)
    return html


# Defaults matching branding.h
DEFAULTS = {
    "BRAND_NAME": "Serin",
    "BRAND_AP_PREFIX": "Serin",
    "BRAND_AP_PASSWORD": "serinlabs",
    "BRAND_MODEL": "CN105",
    "BRAND_THEME_COLOR": "#1a73e8",
}


def embed(input_file: str, output_file: str, brand_vars: dict,
          notices_file: str = DEFAULT_NOTICES) -> None:
    if not os.path.isfile(input_file):
        print(f"ERROR: {input_file} not found", file=sys.stderr)
        sys.exit(1)

    with open(input_file, "rb") as f:
        raw = f.read()

    # Template substitution: replace {{KEY}} with value
    text = raw.decode("utf-8")
    for key, val in brand_vars.items():
        text = text.replace("{{" + key + "}}", val)

    # Minify inline CSS, JS, and inter-tag whitespace
    pre_min = len(text)
    text = _minify_html(text)

    # After minifying: the notice texts are verbatim and must not be touched.
    if "{{NOTICES_HTML}}" in text:
        if not os.path.isfile(notices_file):
            print(f"ERROR: {notices_file} not found", file=sys.stderr)
            sys.exit(1)
        with open(notices_file, encoding="utf-8") as f:
            notices = render_notices_html(parse_notices(f.read()))
        pre_min += len(notices)
        text = text.replace("{{NOTICES_HTML}}", notices)
    raw = text.encode("utf-8")

    compressed = gzip.compress(raw, compresslevel=9)
    raw_size = len(raw)
    gz_size = len(compressed)

    os.makedirs(os.path.dirname(os.path.abspath(output_file)), exist_ok=True)
    with open(output_file, "wb") as f:
        f.write(compressed)

    print(f"Embedded {input_file}")
    print(f"  Original:    {pre_min:,} bytes")
    print(f"  Minified:    {raw_size:,} bytes ({pre_min - raw_size:,} saved)")
    print(f"  Gzipped:     {gz_size:,} bytes")
    print(f"  Ratio:       {gz_size / pre_min * 100:.1f}%")
    print(f"  Output:      {output_file}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Gzip HTML with brand template substitution")
    parser.add_argument("--input", required=True, help="Input HTML file")
    parser.add_argument("--output", required=True, help="Output .gz file")
    parser.add_argument("--brand-name", default=DEFAULTS["BRAND_NAME"])
    parser.add_argument("--brand-ap-prefix", default=DEFAULTS["BRAND_AP_PREFIX"])
    parser.add_argument("--brand-ap-password", default=DEFAULTS["BRAND_AP_PASSWORD"])
    parser.add_argument("--brand-model", default=DEFAULTS["BRAND_MODEL"])
    parser.add_argument("--brand-theme-color", default=DEFAULTS["BRAND_THEME_COLOR"])
    parser.add_argument("--fw-version", default="0.0.0-dev", help="Firmware version from git/CMake")
    parser.add_argument("--board-fw-id", default="", help="Board key in the release index; empty hides the version menu")
    parser.add_argument("--update-versions-url", default="", help="Release index (versions.json) URL; empty hides the version menu and the beta toggle")
    parser.add_argument("--support-url", default="", help="Help & Support link in the footer; empty hides it")
    parser.add_argument("--notices", default=DEFAULT_NOTICES, help="Third-party notices file rendered into {{NOTICES_HTML}}")
    args = parser.parse_args()

    brand_vars = {
        "BRAND_NAME": args.brand_name,
        "BRAND_AP_PREFIX": args.brand_ap_prefix,
        "BRAND_AP_PASSWORD": args.brand_ap_password,
        "BRAND_MODEL": args.brand_model,
        "BRAND_THEME_COLOR": args.brand_theme_color,
        "FW_VERSION": args.fw_version,
        "BOARD_FW_ID": args.board_fw_id,
        "UPDATE_VERSIONS_URL": args.update_versions_url,
        "SUPPORT_URL": args.support_url,
    }

    embed(args.input, args.output, brand_vars, args.notices)


if __name__ == "__main__":
    main()
