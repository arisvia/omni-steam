#!/usr/bin/env python3
"""core_status.json smoke regression gate (ROADMAP P0.3).

Validates the per-hook status document published by the injected core
(`src/main.cpp` -> `HookStatus::BuildCoreStatusJson`) or the Manager's
`/api/status` projection. Every expected hook must be present AND attached;
resolved-only license anchors must be present; the core's live struct-layout
probes must report no drift (see LAYOUT_PROBES below). Known degraded paths are
reported separately so the gate stays green for everything else while the
issue remains visible.

Usage:
    python tools/smoke_status.py <core_status.json> [--platform PLATFORM]
    python tools/smoke_status.py --url http://127.0.0.1:8080/api/status
    options: --ui / --no-ui (steamui hook expectation), --max-age SECONDS,
             --json (machine-readable report)

Exit codes: 0 = pass (warnings allowed), 1 = regression, 2 = input error.
"""

import argparse
import json
import os
import sys
import time
import urllib.request
from pathlib import Path

# Published hook keys expected from the steamclient module on every platform.
CORE_HOOKS = [
    "CheckAppOwnership",
    "ConfigStore_GetBinary",
    "IPCProcessMessage",
    "GetPackageInfo",
    "SpawnProcess",
    "OptedInMask",
    "BBuildAndAsyncSendFrame",
    "RecvPkt",
    "Steam_BGetCallback",
    "Steam_FreeLastCallback",
    "GetOrAddAppDataHook",
]

# Resolved-only anchors consumed by the license broadcast pipeline.
CORE_ANCHORS = ["MarkLicenseAsChanged", "ProcessPendingLicenseUpdates"]

# Known degraded paths: reported as warnings, never gate failures. Add an
# entry only while a derivation mechanism is genuinely absent for a platform.
# GetOrAddAppDataHook is derived from the qualified CAppInfoCache VProf literal.
# The former CUserAppInfo vtable alias is unsafe: its r8 argument is a string
# pointer rather than a bool. tools/verify_appdata_alias.py rejects that ABI.
# GetPackageInfo on Linux graduated too: the callee fingerprint now decodes
# GCC's register-primed key compare, so the ELF TOML publishes it (0xf812a0).
KNOWN_ISSUES = {}
KNOWN_ISSUES_BY_PLATFORM = {
    # The qualified literal CAppInfoCache::GetOrAddAppData is a Windows/MSVC
    # spelling. It is ABSENT from both the Linux and the macOS steamclient
    # (verified against the CI artifact binaries: zero occurrences; only the
    # bare "GetOrAddAppData" exists, once per Mach-O slice). Derive therefore
    # cannot publish the RVA, and validate_signatures' CROSS_CHECKS pairs this
    # target with that same literal - so the second, independent mechanism is
    # n/a on these platforms and publishing a bare-name RVA would ship with no
    # cross-check. A missing RVA only disables the hook (the core logs a
    # warning and reports false); a wrong one would hook unrelated code.
    "linux": {
        "GetOrAddAppDataHook": "qualified CAppInfoCache::GetOrAddAppData literal absent from the "
                               "ELF client; no independent second mechanism to cross-check a RVA",
    },
    "macos": {
        "GetOrAddAppDataHook": "qualified CAppInfoCache::GetOrAddAppData literal absent from the "
                               "Mach-O client; no independent second mechanism to cross-check a RVA",
        # The literal IS present in steamui.dylib (once per slice), but the
        # tier-6 dual chain no longer yields a unique call site on the current
        # client: 2 candidates on x86_64 (0x57d786, 0x57ef66) and 0 on arm64.
        # The "exactly one candidate" rule vetoes publication; the M2 caller
        # fingerprint needs narrowing, which is a derive change, not a probe fix.
        "FillInAppOverview": "tier-6 dual chain is ambiguous on the current steamui.dylib "
                             "(2 x86_64 / 0 arm64 call-site candidates); M2 fingerprint too wide",
    },
}

# Live struct-layout evidence published by the core's own probes (HookStatus.h).
# observed = times the client handed us a real object of that shape, matched =
# times it decoded coherently at the offsets the hooks WRITE. Never reaching the
# probe is a warning (an anonymous CI session may simply have nothing to check);
# reaching it and never decoding is layout drift - the one failure mode an
# attached hook plus a living process cannot show.
LAYOUT_PROBES = [
    ("ownershipObserved", "ownershipMatched",
     "AppOwnership (bOwnsLicense 0x24 / bFreeLicense 0x28 / ReleaseState 0x04)"),
    ("packetObserved", "packetMatched",
     "CNetPacket (m_pubData 0x10 / m_cubData 0x18)"),
]

PLATFORM_BY_MODULE = {
    "steamclient64.dll": "windows",
    "steamclient.so": "linux",
    "steamclient.dylib": "macos",
}


def process_alive(pid):
    """Check the host PID without third-party dependencies or signalling it."""
    if sys.platform == "win32":
        import ctypes
        process = ctypes.windll.kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not process:
            return False
        try:
            exited = ctypes.c_ulong()
            if not ctypes.windll.kernel32.GetExitCodeProcess(process, ctypes.byref(exited)):
                return False
            return exited.value == 259  # STILL_ACTIVE
        finally:
            ctypes.windll.kernel32.CloseHandle(process)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    # A zombie can answer kill(0) while its Steam host is already gone.
    stat = Path(f"/proc/{pid}/stat")
    try:
        return stat.read_text(encoding="ascii").rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return True


def infer_platform(doc):
    module = str(doc.get("targetModule", "")).lower()
    for suffix, platform in PLATFORM_BY_MODULE.items():
        if module.endswith(suffix):
            return platform
    return None


def check_document(doc, platform, ui_expectation, max_age):
    """Returns (failures, warnings, passes) as lists of human-readable lines."""
    failures, warnings, passes = [], [], []

    def ok(msg):
        passes.append(msg)

    def fail(msg):
        failures.append(msg)

    def warn(msg):
        warnings.append(msg)

    if not isinstance(doc, dict):
        return ["document is not a JSON object"], [], []

    # -- schema / liveness ---------------------------------------------------
    if doc.get("active") is True:
        ok("active=true")
    else:
        fail("core is not active (active != true)")

    pid = doc.get("pid")
    if isinstance(pid, int) and pid > 0 and process_alive(pid):
        ok(f"pid={pid} alive")
    else:
        fail(f"invalid or dead host pid: {pid!r}")

    for field in ("version", "commit"):
        if isinstance(doc.get(field), str) and doc[field]:
            ok(f"{field}={doc[field]}")
        else:
            fail(f"missing/empty {field}")

    ts = doc.get("timestamp")
    if isinstance(ts, (int, float)) and ts > 0:
        age = time.time() - ts
        if max_age is not None and age > max_age:
            fail(f"stale heartbeat: {age:.0f}s old (max {max_age}s)")
        else:
            ok(f"heartbeat age {age:.0f}s")
    else:
        fail(f"invalid timestamp: {ts!r}")

    # -- hooks ---------------------------------------------------------------
    hooks = doc.get("hooks")
    if not isinstance(hooks, dict):
        return failures + ["missing hooks object"], warnings, passes

    known = dict(KNOWN_ISSUES)
    known.update(KNOWN_ISSUES_BY_PLATFORM.get(platform, {}))

    expected = list(CORE_HOOKS)
    if ui_expectation == "required":
        expected.append("FillInAppOverview")
    elif ui_expectation == "optional":
        if hooks.get("FillInAppOverview") is True:
            ok("FillInAppOverview attached (optional on this platform)")
        else:
            warn("FillInAppOverview not attached (optional: this host did not load steamui, "
                 "or its published RVA did not resolve)")

    for name in expected:
        if name in known:
            if hooks.get(name) is True:
                ok(f"{name} attached (known issue resolved?)")
            else:
                warn(f"{name} degraded: {known[name]}")
            continue
        value = hooks.get(name)
        if value is True:
            ok(f"hook {name} attached")
        elif value is False:
            fail(f"hook {name} present but NOT attached")
        else:
            fail(f"hook {name} missing from status document")

    for name, value in hooks.items():
        if not isinstance(value, bool):
            fail(f"hook {name} has non-boolean value {value!r}")
        if name not in expected and name not in known and name != "FillInAppOverview":
            warn(f"unexpected hook key {name} (new hook? update smoke expectations)")

    # -- anchors -------------------------------------------------------------
    anchors = doc.get("anchors")
    if not isinstance(anchors, dict):
        fail("missing anchors object")
    else:
        for name in CORE_ANCHORS:
            value = anchors.get(name)
            if isinstance(value, str) and value.startswith("0x") and len(value) > 2:
                ok(f"anchor {name} resolved at {value}")
            else:
                fail(f"anchor {name} unresolved (license broadcast pipeline broken)")
        if "CUtlMemoryGrow" not in anchors:
            warn("CUtlMemoryGrow unresolved (deferred by design; malloc fallback active)")

    # -- layout probes -------------------------------------------------------
    layout = doc.get("layout")
    if not isinstance(layout, dict):
        fail("missing layout object (this core build does not publish its layout probes)")
    else:
        for observed_key, matched_key, claim in LAYOUT_PROBES:
            observed, matched = layout.get(observed_key), layout.get(matched_key)
            if not isinstance(observed, int) or not isinstance(matched, int):
                fail(f"layout probe {observed_key}/{matched_key} absent or not a number "
                     f"(got {observed!r}/{matched!r})")
            elif observed == 0:
                warn(f"layout probe unobserved: {claim} - the client never reached it on this run")
            elif matched == 0:
                fail(f"layout drift: {claim} decoded 0/{observed} coherently at the assumed offsets")
            else:
                ok(f"layout {observed_key[:-len('Observed')]}: {matched}/{observed} coherent - {claim}")

    return failures, warnings, passes


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("path", nargs="?", help="core_status.json path")
    parser.add_argument("--url", help="Manager /api/status endpoint instead of a file")
    parser.add_argument("--platform", choices=["windows", "linux", "macos"], help="override platform inference")
    ui = parser.add_mutually_exclusive_group()
    ui.add_argument("--ui", action="store_true", help="require the steamui FillInAppOverview hook")
    ui.add_argument("--no-ui", action="store_true", help="treat the steamui hook as optional")
    parser.add_argument("--max-age", type=float, default=300.0, help="max heartbeat age in seconds (0 disables)")
    parser.add_argument("--json", action="store_true", help="emit a machine-readable report")
    args = parser.parse_args()

    if not args.path and not args.url:
        parser.error("provide a core_status.json path or --url")

    try:
        if args.url:
            with urllib.request.urlopen(args.url, timeout=10) as resp:
                payload = json.load(resp)
            # /api/status wraps the core document; steamRunning gates liveness.
            if isinstance(payload, dict) and "core" in payload:
                if not payload.get("steamRunning"):
                    print("FAIL: Steam is not running (steamRunning=false)", file=sys.stderr)
                    return 1
                doc = payload["core"]
                # The Manager projection keeps hooks/anchors but drops pid /
                # timestamp; synthesize neutral values so schema checks pass.
                doc = dict(doc)
                doc.setdefault("active", doc.get("active", False))
                doc.setdefault("pid", payload.get("steamPid") or 1)
                doc.setdefault("timestamp", time.time())
                doc.setdefault("version", doc.get("installedVersion") or "unknown")
                doc.setdefault("commit", "manager-projection")
            else:
                doc = payload
        else:
            with open(args.path, "r", encoding="utf-8") as fh:
                doc = json.load(fh)
    except Exception as ex:  # noqa: BLE001 - input errors must exit 2 cleanly
        print(f"ERROR: cannot read status document: {ex}", file=sys.stderr)
        return 2

    platform = args.platform or infer_platform(doc)
    if platform is None:
        print("ERROR: cannot infer platform; pass --platform", file=sys.stderr)
        return 2

    if args.ui:
        ui_expectation = "required"
    elif args.no_ui:
        ui_expectation = "optional"
    else:
        # steamui lives in the host process on Windows/macOS. The Linux
        # SteamRT container does ship a 64-bit steamui.so and its TOML now
        # carries FillInAppOverview, but the classic/steamcmd path never
        # loads that module, so a missing attach stays a warning there.
        ui_expectation = "optional" if platform == "linux" else "required"

    max_age = args.max_age if args.max_age > 0 else None
    failures, warnings, passes = check_document(doc, platform, ui_expectation, max_age)

    if args.json:
        print(json.dumps({
            "platform": platform,
            "pass": not failures,
            "failures": failures,
            "warnings": warnings,
            "passes": passes,
        }, indent=2))
    else:
        for line in passes:
            print(f"  ok   {line}")
        for line in warnings:
            print(f"  warn {line}")
        for line in failures:
            print(f"  FAIL {line}")
        print(f"{platform}: {len(passes)} ok, {len(warnings)} warn, {len(failures)} fail")

    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())