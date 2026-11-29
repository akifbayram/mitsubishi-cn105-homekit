#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
python3 -B test_third_party_notices.py
