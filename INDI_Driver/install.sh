#!/usr/bin/env bash
#
# Build, test, install, and register the DarkSkyGeek Wireless Flat Panel INDI
# driver on Raspberry Pi OS / Debian.
#
# Usage:
#   ./INDI_Driver/install.sh [--install-deps] [--restart-pins]
#
# Options:
#   --install-deps  Install build dependencies with apt before building.
#   --restart-pins  Restart pins.service after installing/registering the driver.
#                   Without this flag the script never touches a running
#                   Pi'n'Stars/N.I.N.A. instance.
#   -h, --help      Show this help.
#
# The script is safe for an existing Pi'n'Stars setup: it merges the driver's
# entry into Documents/INDI/3rdparty.json (backing it up first) instead of
# replacing the file, and it leaves pins.service running unless explicitly
# asked to restart it.

set -euo pipefail

INSTALL_DEPS=0
RESTART_PINS=0

usage() {
    sed -n '3,20p' "$0" | sed 's/^# \{0,1\}//'
}

for arg in "$@"; do
    case "$arg" in
        --install-deps) INSTALL_DEPS=1 ;;
        --restart-pins) RESTART_PINS=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "error: unknown option: $arg" >&2; usage >&2; exit 2 ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="$SCRIPT_DIR/build"
PINS_REGISTRY="${PINS_REGISTRY:-$HOME/Documents/INDI/3rdparty.json}"

if [ "$INSTALL_DEPS" -eq 1 ]; then
    echo "==> Installing build dependencies (apt)"
    sudo apt-get update -qq
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
        build-essential cmake pkg-config libindi-dev libglib2.0-dev
fi

for tool in cmake c++ pkg-config python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "error: '$tool' not found. Re-run with --install-deps on Debian/Raspberry Pi OS." >&2
        exit 1
    fi
done

echo "==> Configuring"
cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON

echo "==> Building"
cmake --build "$BUILD_DIR" -j"$(nproc)"

echo "==> Running C++ state tests"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> Installing to /usr/bin/indi_darkskygeek_flatpanel"
sudo cmake --install "$BUILD_DIR" --prefix /usr

if [ -d "$(dirname "$PINS_REGISTRY")" ]; then
    echo "==> Registering driver in $PINS_REGISTRY"
    cp -n "$PINS_REGISTRY" "$PINS_REGISTRY.bak.$(date +%Y%m%d-%H%M%S)" 2>/dev/null || true
    python3 - "$PINS_REGISTRY" <<'PY'
import json
import sys

path = sys.argv[1]
with open(path, "r", encoding="utf-8") as handle:
    data = json.load(handle)

entry = {
    "Name": "indi_darkskygeek_flatpanel",
    "Label": "DarkSkyGeek Wireless Flat Panel",
    "Type": "flatpanel",
}
flatpanel = data.setdefault("flatpanel", [])
flatpanel = [item for item in flatpanel if item.get("Name") != entry["Name"]]
flatpanel.append(entry)
data["flatpanel"] = flatpanel

with open(path, "w", encoding="utf-8") as handle:
    json.dump(data, handle, indent=2)
    handle.write("\n")

print("Registered:", entry)
PY
else
    echo "==> Pi'n'Stars registry directory not found ($(dirname "$PINS_REGISTRY")); skipping registry update."
    echo "    Add this entry manually to your client's flatpanel driver list:"
    echo '    {"Name":"indi_darkskygeek_flatpanel","Label":"DarkSkyGeek Wireless Flat Panel","Type":"flatpanel"}'
fi

if [ "$RESTART_PINS" -eq 1 ]; then
    echo "==> Restarting pins.service"
    sudo systemctl restart pins.service
    for _ in $(seq 1 30); do
        sleep 1
        if systemctl is-active --quiet pins.service && pgrep -x indiserver >/dev/null 2>&1; then
            break
        fi
    done
    echo "pins.service: $(systemctl is-active pins.service)"
else
    echo "==> pins.service was NOT restarted. Restart it (or reconnect in Pi'n'Stars) when convenient."
fi

echo "Done. Driver: /usr/bin/indi_darkskygeek_flatpanel"
