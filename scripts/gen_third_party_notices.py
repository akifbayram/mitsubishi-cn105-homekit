#!/usr/bin/env python3
"""Regenerate THIRD_PARTY_NOTICES.txt from the license files of the code that
is linked into the firmware.

Run it after changing a dependency or the ESP-IDF version:

    python3 scripts/gen_third_party_notices.py --idf-path "$IDF_PATH"

The output is committed. The build does not run this script; it embeds the
committed file as the /licenses page (scripts/embed_html_idf.py), and the
release attaches the same file. test/third_party_notices/ pins the format and
checks that every component in dependencies.lock has an entry.

The entry list below is the set of third-party code in the published images
(NanoC6 and AtomS3 Lite), taken from their link maps and from ESP-IDF's
docs/en/COPYRIGHT.rst. An archive that appears in a link map without an entry
here is a missing notice.
"""

import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTPUT = os.path.join(ROOT, "THIRD_PARTY_NOTICES.txt")

SECTION_RULE = "=" * 80
BODY_RULE = "-" * 80

HOMEKIT = "components/esp-homekit-sdk/components/homekit"

PREAMBLE = """\
THIRD-PARTY SOFTWARE NOTICES

This firmware includes the open source software listed below. Each entry
gives the license the software is used under, followed by its copyright
notice and license text.
"""

APACHE_REF = (
    "Licensed under the Apache License, Version 2.0. The full license text is\n"
    'in the "Apache License 2.0" entry of this file.'
)

# The trees below ship no license file for these two, only an SPDX identifier
# or a one-line statement, so the text is the license as published upstream.
BSD_DISCLAIMER_AUTHOR = """\
THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."""

NET80211_TEXT = f"""\
Copyright (C) 2004-2008 Sam Leffler, Errno Consulting
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

{BSD_DISCLAIMER_AUTHOR}"""

TLSF_TEXT = """\
Copyright (c) 2006-2016, Matthew Conte
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in the
      documentation and/or other materials provided with the distribution.
    * Neither the name of the copyright holder nor the
      names of its contributors may be used to endorse or promote products
      derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL MATTHEW CONTE BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."""

GCC_TEXT = """\
libstdc++ and libgcc are part of the GNU Compiler Collection.
Copyright (C) Free Software Foundation, Inc.

They are licensed under the GNU General Public License, version 3 or later,
with the GCC Runtime Library Exception, version 3.1, and are used in this
firmware under that exception.

    https://www.gnu.org/licenses/gpl-3.0.html
    https://www.gnu.org/licenses/gcc-exception-3.1.html"""

ACKNOWLEDGMENTS = """\
Built on work from:

SwiCago/HeatPump
    The original CN105 protocol library and compatibility documentation.
    https://github.com/SwiCago/HeatPump

esphome-mitsubishiheatpump
    Early ESPHome integration.
    https://github.com/geoffdavis/esphome-mitsubishiheatpump

MitsubishiCN105ESPHome
    ESPHome component with comprehensive CN105 protocol implementation.
    https://github.com/echavet/MitsubishiCN105ESPHome

muart-group
    Community documentation and protocol research.
    https://muart-group.github.io/"""


class Roots:
    def __init__(self, idf):
        self.idf = idf

    def path(self, root, rel):
        return os.path.join(self.idf if root == "idf" else ROOT, rel)


def read(roots, root, rel, lines=None, strip=None, until=None):
    """Text of a file, optionally a 1-based inclusive line range.

    strip removes a comment prefix from every line ("//" or "*"); until cuts
    the text before the first line that starts with the given string.
    """
    path = roots.path(root, rel)
    if not os.path.isfile(path):
        sys.exit(f"ERROR: license source missing: {path}")
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read().replace("\r\n", "\n")
    rows = text.split("\n")
    if lines:
        rows = rows[lines[0] - 1:lines[1]]
    if strip == "//":
        rows = [re.sub(r"^// ?", "", r) for r in rows]
    elif strip == "*":
        rows = [re.sub(r"^\s*/?\*+/? ?", "", r) for r in rows]
    if until:
        for i, r in enumerate(rows):
            if r.startswith(until):
                rows = rows[:i]
                break
    return "\n".join(r.rstrip() for r in rows).strip("\n")


def between(text, start, end):
    """The part of text from the line after `start` up to the line `end`."""
    body = text.split(start, 1)[1].split(end, 1)[0]
    # Drop the reST underline that follows the heading.
    return re.sub(r"^=+\n", "", body.lstrip("\n")).strip("\n")


def entries(r):
    """(name, license, source URL, body) for every notice, in file order."""
    copyright_rst = read(r, "idf", "docs/en/COPYRIGHT.rst")
    return [
        ("This firmware", "MIT",
         "https://github.com/akifbayram/mitsubishi-cn105-homekit",
         # The MIT text only: the file's own third-party summary follows a rule.
         read(r, "project", "LICENSE", until=SECTION_RULE)),

        ("ESP-IDF", "Apache-2.0",
         "https://github.com/espressif/esp-idf",
         "Espressif IoT Development Framework, including the bootloader and the\n"
         "Wi-Fi, Bluetooth, PHY and coexistence libraries that ship in binary form.\n\n"
         "Copyright (C) 2015-2023 Espressif Systems.\n\n" + APACHE_REF),

        ("ESP HomeKit SDK", "Espressif MIT",
         "https://github.com/espressif/esp-homekit-sdk",
         read(r, "project", f"{HOMEKIT}/esp_hap_core/src/esp_hap_main.c",
              lines=(2, 22), strip="*")),

        ("mu_srp (ESP HomeKit SDK)", "Apache-2.0",
         "https://github.com/espressif/esp-homekit-sdk",
         "SRP-6a implementation distributed with the ESP HomeKit SDK.\n\n"
         "Copyright Espressif Systems (Shanghai) PTE LTD.\n\n" + APACHE_REF),

        ("RFC 6234 SHA and HKDF code (ESP HomeKit SDK)", "BSD-3-Clause",
         "https://www.rfc-editor.org/rfc/rfc6234",
         read(r, "project", f"{HOMEKIT}/hkdf-sha/upstream/sha.h",
              lines=(4, 38))),

        ("FreeRTOS Kernel", "MIT",
         "https://github.com/FreeRTOS/FreeRTOS-Kernel",
         "Copyright (C) Amazon.com, Inc. or its affiliates. All Rights Reserved.\n\n"
         + read(r, "idf", "components/freertos/FreeRTOS-Kernel/LICENSE.md")),

        ("lwIP", "BSD-3-Clause",
         "https://savannah.nongnu.org/projects/lwip/",
         read(r, "idf", "components/lwip/lwip/COPYING")),

        ("Mbed TLS", "Apache-2.0",
         "https://github.com/Mbed-TLS/mbedtls",
         "Copyright The Mbed TLS Contributors.\n\n"
         "Mbed TLS is offered under Apache-2.0 OR GPL-2.0-or-later. This firmware\n"
         "uses it under the Apache License, Version 2.0. The full license text is\n"
         'in the "Apache License 2.0" entry of this file.'),

        ("wpa_supplicant", "BSD-3-Clause",
         "https://w1.fi/wpa_supplicant/",
         read(r, "idf", "components/wpa_supplicant/README", lines=(4, 42))),

        ("Apache Mynewt NimBLE", "Apache-2.0",
         "https://github.com/apache/mynewt-nimble",
         read(r, "idf", "components/bt/host/nimble/nimble/NOTICE")
         + "\n\n" + APACHE_REF),

        ("Newlib", "BSD and others",
         "https://sourceware.org/newlib/",
         read(r, "idf", "components/newlib/COPYING.NEWLIB")),

        ("GCC runtime libraries", "GPL-3.0-or-later WITH GCC-exception-3.1",
         "https://gcc.gnu.org/", GCC_TEXT),

        ("cJSON", "MIT",
         "https://github.com/DaveGamble/cJSON",
         read(r, "idf", "components/json/cJSON/LICENSE")),

        ("HTTP Parser", "MIT",
         "https://github.com/nodejs/http-parser",
         read(r, "idf", "components/http_parser/LICENSE.txt", strip="*")),

        ("argtable3", "BSD-3-Clause",
         "https://github.com/argtable/argtable3",
         read(r, "idf", "components/console/argtable3/LICENSE")),

        ("linenoise", "BSD-2-Clause",
         "https://github.com/antirez/linenoise",
         read(r, "idf", "components/console/linenoise/LICENSE")),

        ("TLSF allocator", "BSD-3-Clause",
         "https://github.com/espressif/tlsf", TLSF_TEXT),

        ("UBSAN runtime", "BSD-2-Clause",
         "https://github.com/espressif/esp-idf",
         read(r, "idf", "components/esp_system/ubsan.c",
              lines=(1, 25), strip="//")),

        ("FreeBSD net80211", "BSD-2-Clause",
         "https://github.com/freebsd/freebsd-src/tree/master/sys/net80211",
         NET80211_TEXT),

        ("Xtensa HAL", "MIT",
         "https://github.com/espressif/esp-idf",
         between(copyright_rst, "Xtensa libhal MIT License\n",
                 "TinyBasic Plus MIT License\n")),

        ("libsodium", "ISC",
         "https://github.com/jedisct1/libsodium",
         read(r, "project", "managed_components/espressif__libsodium/LICENSE",
              strip="*")),

        ("jsmn", "MIT",
         "https://github.com/zserge/jsmn",
         read(r, "project", "managed_components/espressif__jsmn/LICENSE")),

        ("mdns", "Apache-2.0",
         "https://components.espressif.com/components/espressif/mdns",
         "Copyright Espressif Systems (Shanghai) CO LTD.\n\n" + APACHE_REF),

        ("led_strip", "Apache-2.0",
         "https://components.espressif.com/components/espressif/led_strip",
         "Copyright Espressif Systems (Shanghai) CO LTD.\n\n" + APACHE_REF),

        ("json_parser", "Apache-2.0",
         "https://components.espressif.com/components/espressif/json_parser",
         "Copyright 2020 Piyush Shah <shahpiyushv@gmail.com>\n\n" + APACHE_REF),

        ("json_generator", "Apache-2.0",
         "https://components.espressif.com/components/espressif/json_generator",
         "Copyright 2020 Piyush Shah <shahpiyushv@gmail.com>\n\n" + APACHE_REF),

        ("Monocypher", "BSD-2-Clause OR CC0-1.0",
         "https://monocypher.org/",
         read(r, "project", "main/sl2_monocypher/monocypher.c",
              lines=(3, 52), strip="//")),

        ("Apache License 2.0", "License text",
         "https://www.apache.org/licenses/LICENSE-2.0",
         read(r, "idf", "LICENSE")),

        ("Acknowledgments", "", "", ACKNOWLEDGMENTS),
    ]


def render(items):
    out = [PREAMBLE]
    for name, lic, url, body in items:
        for rule in (SECTION_RULE, BODY_RULE):
            if any(line == rule for line in body.split("\n")):
                sys.exit(f"ERROR: {name}: body contains a separator line")
        out.append(SECTION_RULE)
        out.append(name)
        if lic:
            out.append(f"License: {lic}")
        if url:
            out.append(f"Source: {url}")
        out.append(BODY_RULE)
        out.append(body)
        out.append("")
    return "\n".join(out)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--idf-path", default=os.environ.get("IDF_PATH"),
                   help="ESP-IDF checkout to read license files from")
    p.add_argument("--output", default=OUTPUT)
    p.add_argument("--check", action="store_true",
                   help="exit 1 if the committed file differs")
    args = p.parse_args()
    if not args.idf_path or not os.path.isdir(args.idf_path):
        sys.exit("ERROR: pass --idf-path or set IDF_PATH")

    text = render(entries(Roots(args.idf_path)))
    if args.check:
        with open(args.output, encoding="utf-8") as f:
            if f.read() != text:
                sys.exit(f"{args.output} is out of date; rerun {sys.argv[0]}")
        print(f"{args.output} is up to date")
        return
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(text)
    print(f"Wrote {args.output}: {text.count(SECTION_RULE)} entries, {len(text):,} bytes")


if __name__ == "__main__":
    main()
