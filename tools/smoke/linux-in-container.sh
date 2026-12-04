#!/usr/bin/env bash
# Run inside the omnisteam-linux-smoke container (repo mounted at /work).
# Builds the core, fetches current signatures, launches Steam under Xvfb with
# LD_PRELOAD injection and gates the result with tools/smoke_status.py.
#
# Mirrors .github/workflows/hook-smoke.yml's Linux job: the pressure-vessel
# container hop drops LD_PRELOAD entries whose paths are invisible inside it
# (/work is not shared, ~/.local/share/Steam is), so the core is deployed to
# the production location before launch.
set -e
cd /work

export OMNISTEAM_CACHE_DIR=/work/smoke-cache
mkdir -p "$OMNISTEAM_CACHE_DIR"

if [ ! -d "$OMNISTEAM_CACHE_DIR/signatures" ]; then
    git fetch origin data
    git archive origin/data signatures | tar -x -C "$OMNISTEAM_CACHE_DIR"
fi

cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF -G Ninja
cmake --build build --target omnisteam_core

LIB=$(find build -name 'libomnisteam.so' | head -1)
[ -n "$LIB" ] || { echo "libomnisteam.so not built"; exit 1; }

# glibc verdict: SteamRT steamrt3c is glibc 2.31; anything newer is silently
# skipped by the runtime's ld.so at the container hop.
echo "[smoke] core requires: $(readelf --version-info "$LIB" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -V | uniq | tail -3 | tr '\n' ' ')"

# Deploy to the production location so the preload survives pressure-vessel.
mkdir -p "$HOME/.local/share/Steam/ubuntu12_64"
cp "$LIB" "$HOME/.local/share/Steam/ubuntu12_64/libomnisteam.so"
LIB="$HOME/.local/share/Steam/ubuntu12_64/libomnisteam.so"
export LD_PRELOAD="$LIB"
echo "[smoke] injecting $LD_PRELOAD"

export GTK_A11Y=none
# The /usr/bin/steam launcher blocks in steamdeps on headless environments
# (interactive dependency prompt). Extract the bootstrap the launcher would
# have copied and run steam.sh directly WITH preload, same as CI.
BOOT=$(dpkg -L steam-launcher 2>/dev/null | grep -E 'bootstrap.*\.tar' | head -1)
if [ -n "$BOOT" ] && [ -f "$BOOT" ]; then
    tar -xf "$BOOT" -C "$HOME/.local/share/Steam"
fi
if [ -f "$HOME/.local/share/Steam/steam.sh" ]; then
    xvfb-run -a "$HOME/.local/share/Steam/steam.sh" +login anonymous 2>&1 | tee steam-console.log &
else
    xvfb-run -a steam +login anonymous 2>&1 | tee steam-console.log &
fi
STEAM_PID=$!

STATUS_DEFAULT="$HOME/.local/share/Steam/config/omnisteam/cache/core_status.json"
for i in $(seq 1 60); do
    sleep 5
    [ -f "$OMNISTEAM_CACHE_DIR/core_status.json" ] && break
    [ -f "$STATUS_DEFAULT" ] && break
done
STATUS_DEFAULT="$HOME/.cache/omnisteam/core_status.json"
# cache dir instead of ours. Accept both, same as the CI gate.
if [ ! -f "$OMNISTEAM_CACHE_DIR/core_status.json" ] && [ -f "$STATUS_DEFAULT" ]; then
    cp "$STATUS_DEFAULT" "$OMNISTEAM_CACHE_DIR/core_status.json"
    echo "[smoke] core_status.json came from the default cache dir (env sanitized by pressure-vessel)"
fi
if [ ! -f "$OMNISTEAM_CACHE_DIR/core_status.json" ]; then
    echo "[smoke] FAIL: core_status.json never appeared"
    echo "[smoke] hint: see hook-smoke.yml's direct-host relaunch fallback (runtime ld.so + LD_LIBRARY_PATH)"
    kill $STEAM_PID 2>/dev/null || true
    exit 1
fi
sleep 10
python3 tools/smoke_status.py "$OMNISTEAM_CACHE_DIR/core_status.json" --platform linux --max-age 120
RC=$?
kill $STEAM_PID 2>/dev/null || true
pkill -x steam 2>/dev/null || true
exit $RC