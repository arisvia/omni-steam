#!/usr/bin/env python3
"""
OmniSteam Unified Depot Key Harvester & Merger (OMKY v1).

Used BOTH locally and in CI (`.github/workflows/process_depot_keys.yml`) to:
  1. Harvest depot decryption keys from:
     - ManifestHub3 Git repository branches (incremental by branch commit SHA)
     - 3a.lol (Discourse forum) posts + login-protected `.lua` attachments
     - Local inbox / dragged-in `.lua`, `.vdf`, `.txt`, `.json` files
  2. Merge into `depotkeys.bin` (shared distribution DB) and/or
     `depotkeys_local.bin` (local overlay that survives remote refreshes).

Safety rules:
  - Never executes downloaded Lua; parses text with strict regex only.
  - Rejects non-64-hex, all-zero / all-f, and low-entropy keys.
  - Never overwrites an existing different key unless `--overwrite` is given.
  - Skips likely AppID-as-DepotID typos from `addappid()` when the ID equals
    the thread's main AppID without a matching `setManifestid()` reference.

Credentials (3a.lol) are read ONLY from CLI args or environment variables:
  OMNISTEAM_3A_USER, OMNISTEAM_3A_PASS
Nothing is hardcoded or written into tracked files.
"""

import argparse
import hashlib
import html
import http.cookiejar
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Set, Tuple

# --- Self-contained OMKY v1 pack/unpack (mirrors depot_key_tool.py so this file
# --- can be copied and run standalone on any machine with Python 3.8+). ---
OMKY_MAGIC = b"OMKY"
OMKY_VERSION = 1
OMKY_ENTRY_SIZE = 36


def validate_hex_key(key_hex: str) -> Optional[bytes]:
    clean = key_hex.strip().lower()
    if len(clean) != 64 or not re.fullmatch(r"[0-9a-f]{64}", clean):
        return None
    if clean == "0" * 64 or clean == "f" * 64:
        return None
    if len(set(clean)) < 8:
        return None
    try:
        return bytes.fromhex(clean)
    except ValueError:
        return None


def pack_keys_to_bin(keys_dict: Dict[int, str], output_path: str) -> int:
    import struct
    valid_entries: List[Tuple[int, bytes]] = []
    dropped = 0
    for depot_id, key_hex in keys_dict.items():
        raw_key = validate_hex_key(str(key_hex))
        if raw_key and 0 < int(depot_id) < 2**32:
            valid_entries.append((int(depot_id), raw_key))
        else:
            dropped += 1
    if dropped > 0:
        print(f"[OMKY] Warning: {dropped} invalid-format entries were skipped during packing (never blocks valid keys).")
    valid_entries.sort(key=lambda x: x[0])
    with open(output_path, "wb") as f:
        f.write(struct.pack("<4sII", OMKY_MAGIC, OMKY_VERSION, len(valid_entries)))
        for did, raw_key in valid_entries:
            f.write(struct.pack("<I", did))
            f.write(raw_key)
    return len(valid_entries)


def unpack_bin_to_dict(bin_path: str) -> Dict[int, str]:
    import struct
    with open(bin_path, "rb") as f:
        raw = f.read()
    if len(raw) < 12:
        return {}
    magic, version, count = struct.unpack("<4sII", raw[:12])
    if magic != OMKY_MAGIC or version != OMKY_VERSION:
        raise ValueError(f"Invalid OMKY header in {bin_path}: magic={magic} version={version}")
    if len(raw) < 12 + count * OMKY_ENTRY_SIZE:
        raise ValueError(f"Truncated depotkeys.bin: expected {12 + count * OMKY_ENTRY_SIZE} bytes, got {len(raw)}")
    result: Dict[int, str] = {}
    offset = 12
    for _ in range(count):
        did, key_bytes = struct.unpack("<I32s", raw[offset:offset + OMKY_ENTRY_SIZE])
        result[did] = key_bytes.hex()
        offset += OMKY_ENTRY_SIZE
    return result

USER_AGENT = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
)

ADDAPPID_RE = re.compile(
    r"addappid\s*\(\s*(\d{2,10})\s*(?:,\s*(\d+)\s*(?:,\s*[\"'“”]([0-9a-fA-F]{64})[\"'”])?\s*)?\)",
    re.IGNORECASE,
)
SET_MANIFEST_RE = re.compile(r"setManifestid\s*\(\s*(\d{2,10})\s*,", re.IGNORECASE)
VDF_KEY_RE = re.compile(
    r'"?(\d{2,10})"?\s*\{\s*"DecryptionKey"\s*"([0-9a-fA-F]{64})"',
    re.IGNORECASE | re.DOTALL,
)
# Bare pair on adjacent lines: "2358721" then "hex64" (config.vdf style)
VDF_BARE_PAIR_RE = re.compile(
    r'"(\d{2,10})"\s*\n\s*"([0-9a-fA-F]{64})"',
    re.IGNORECASE,
)
HEX64_RE = re.compile(r"\b([0-9a-fA-F]{64})\b")
URL_RE = re.compile(r"https?://[^\s<>()\]\"'，。；]+")
QUARK_URL_RE = re.compile(r"https?://pan\.quark\.cn/s/([A-Za-z0-9]+)")
APP_TAG_RE = re.compile(r"\[app(?:=|\])(\d{3,10})", re.IGNORECASE)
LUA_ATTACHMENT_RE = re.compile(r"/uploads/(?:short-url/)?[A-Za-z0-9_.-]+\.lua", re.IGNORECASE)

MANIFESTHUB3_REPO = "https://github.com/manilua-hub/ManifestHub3.git"
DEFAULT_3A_BASE = "https://3a.lol"


def normalize_text(text: str) -> str:
    return (
        text.replace("“", '"')
        .replace("”", '"')
        .replace("’", "'")
        .replace("‘", "'")
        .replace("　", " ")
    )


def html_to_text(cooked_html: str) -> str:
    s = re.sub(r"<br\s*/?>", "\n", cooked_html, flags=re.I)
    s = re.sub(r"</p>\s*<p[^>]*>", "\n\n", s, flags=re.I)
    s = re.sub(r"<[^>]+>", "", s)
    return normalize_text(html.unescape(s))


def extract_keys_from_text(
    text: str,
    source_label: str,
    primary_app_ids: Optional[Set[int]] = None,
    allow_unverified_appid: bool = False,
) -> Tuple[Dict[int, str], List[Tuple[int, str, str]]]:
    """
    Extract {depot_id: hex_key} from Lua / VDF / text.
    Returns (found_dict, skipped_list[(id, key, reason)]).
    """
    text = normalize_text(text)
    found: Dict[int, str] = {}
    skipped: List[Tuple[int, str, str]] = []
    manifest_depot_ids = set(int(m) for m in SET_MANIFEST_RE.findall(text))
    primary_app_ids = primary_app_ids or set()

    def add_candidate(did: int, raw_hex: str, is_from_addappid: bool) -> None:
        clean = raw_hex.lower()
        if validate_hex_key(clean) is None:
            skipped.append((did, clean[:16] + "...", "invalid_entropy"))
            return
        # Guard against addappid(appId, 1, "key") typo when key belongs to a real depot
        if (
            is_from_addappid
            and not allow_unverified_appid
            and did in primary_app_ids
            and did not in manifest_depot_ids
        ):
            skipped.append((did, clean[:16] + "...", "appid_not_in_setManifestid"))
            return
        # Reject uint32 overflow / too-small ids and all-zero placeholder keys
        # (an all-zero key is non-empty in DepotKeyStore lookups and would be used as a real key).
        if did <= 0 or did >= 2**32:
            skipped.append((did, clean[:16] + "...", "depot_id_out_of_uint32"))
            return
        if clean == "0" * 64:
            skipped.append((did, clean[:16] + "...", "all_zero_placeholder_key"))
            return
        if did < 10:
            skipped.append((did, clean[:16] + "...", "too_small_id"))
            return
        found[did] = clean

    # 1. key.vdf / VDF structured blocks
    for m in VDF_KEY_RE.finditer(text):
        add_candidate(int(m.group(1)), m.group(2), is_from_addappid=False)
    for m in VDF_BARE_PAIR_RE.finditer(text):
        add_candidate(int(m.group(1)), m.group(2), is_from_addappid=False)

    # 2. addappid(id, flag, "hex64")
    for m in ADDAPPID_RE.finditer(text):
        key = m.group(3)
        if key:
            add_candidate(int(m.group(1)), key, is_from_addappid=True)

    # 3. Generic JSON or bare `depot_id: hex64` lines in .txt / json
    for m in re.finditer(r'["\']?(\d{3,10})["\']?\s*[:=]\s*["\']?([0-9a-fA-F]{64})["\']?', text):
        did = int(m.group(1))
        if did not in found:
            add_candidate(did, m.group(2), is_from_addappid=False)

    return found, skipped


def merge_into(
    base: Dict[int, str],
    incoming: Dict[int, str],
    source_url: str,
    conflicts: List[dict],
    overwrite: bool = False,
) -> Tuple[int, int]:
    """Returns (added_count, updated_count)."""
    added = 0
    updated = 0
    for did, key in incoming.items():
        if did in base:
            if base[did] == key:
                continue
            conflicts.append({
                "depot_id": did,
                "existing": base[did],
                "incoming": key,
                "source": source_url,
                "overwritten": overwrite,
            })
            if not overwrite:
                continue
            base[did] = key
            updated += 1
        else:
            base[did] = key
            added += 1
    return added, updated


# ---------------------------------------------------------------------------
# Local file / inbox import
# ---------------------------------------------------------------------------

def import_local_paths(
    paths: List[str],
    base: Dict[int, str],
    conflicts: Optional[List[dict]] = None,
    overwrite: bool = False,
) -> Tuple[int, int, int]:
    """Import files/folders (.lua, .txt, .vdf, .json, .zip of lua). Returns (files_scanned, added, updated)."""
    if conflicts is None:
        conflicts = []
    files_scanned = 0
    added_total = 0
    updated_total = 0

    def parse_file_content(content: str, label: str) -> None:
        nonlocal added_total, updated_total
        found, _ = extract_keys_from_text(content, label)
        a, u = merge_into(base, found, label, conflicts, overwrite=overwrite)
        added_total += a
        updated_total += u

    for raw_path in paths:
        p = Path(raw_path).expanduser()
        if not p.exists():
            print(f"[WARN] Path not found, skipping: {p}")
            continue
        candidates = [p] if p.is_file() else sorted(p.rglob("*"))
        for fp in candidates:
            if not fp.is_file():
                continue
            ext = fp.suffix.lower()
            if ext in (".lua", ".txt", ".vdf", ".json", ".cfg", ".md"):
                files_scanned += 1
                try:
                    content = fp.read_text(encoding="utf-8", errors="ignore")
                except OSError:
                    continue
                parse_file_content(content, str(fp))
            elif ext == ".zip":
                files_scanned += 1
                try:
                    with zipfile.ZipFile(fp) as zf:
                        for name in zf.namelist():
                            if name.lower().endswith((".lua", ".vdf", ".txt")):
                                parse_file_content(zf.read(name).decode("utf-8", errors="ignore"), f"{fp}!{name}")
                except Exception as e:
                    print(f"[WARN] Bad zip {fp}: {e}")
    return files_scanned, added_total, updated_total


# ---------------------------------------------------------------------------
# ManifestHub3 incremental Git harvester
# ---------------------------------------------------------------------------

class ManifestHub3Harvester:
    """
    Incremental ManifestHub3 harvester via `git ls-remote` + raw.githubusercontent.
    - Enumerates all branch HEAD SHAs in ~5s using `git ls-remote` (no giant clone).
    - Compares against persisted SHA map so only NEW or UPDATED App branches are
      fetched (highest AppID first = newest games first).
    - Fetches `key.vdf` concurrently with retry/backoff on 429/5xx.
    """

    def __init__(self, cache_dir: Path, repo: str = "manilua-hub/ManifestHub3"):
        self.cache_dir = cache_dir
        self.repo = repo
        self.state_file = cache_dir / "manifesthub3_state.json"

    def collect_appids(self, max_apps: int = 3000, force_all: bool = False) -> Tuple[List[int], Dict[str, str]]:
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["GIT_TERMINAL_PROMPT"] = "0"
        out = subprocess.run(
            ["git", "ls-remote", "--heads", f"https://github.com/{self.repo}.git"],
            capture_output=True, text=True, timeout=60, check=True, env=env,
        ).stdout
        current: Dict[str, str] = {}
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 2 and parts[1].startswith("refs/heads/"):
                branch = parts[1][len("refs/heads/"):]
                if branch.isdigit():
                    current[branch] = parts[0]

        state = {}
        if self.state_file.exists() and self.state_file.stat().st_size > 0:
            try:
                state = json.loads(self.state_file.read_text(encoding="utf-8"))
            except Exception:
                state = {}
        seen_shas: Dict[str, str] = state.get("branch_shas", {})
        changed = [aid for aid, sha in current.items() if seen_shas.get(aid) != sha]
        changed.sort(key=int, reverse=True)  # newest AppIDs first
        selected = changed if force_all else changed[:max_apps]
        self._pending_state = (seen_shas, current)
        return [int(x) for x in selected], current

    def harvest_keys_for_apps(self, app_ids: List[int], workers: int = 8) -> Dict[int, str]:
        from concurrent.futures import ThreadPoolExecutor, as_completed

        found: Dict[int, str] = {}
        headers = {"User-Agent": USER_AGENT}

        def fetch_one(aid: int) -> List[Tuple[str, str]]:
            urls = [
                f"https://raw.githubusercontent.com/{self.repo}/{aid}/key.vdf",
                f"https://maniluahub.com/api/files/{aid}/key",
            ]
            for url in urls:
                for attempt in range(3):
                    try:
                        req = urllib.request.Request(url, headers=headers)
                        with urllib.request.urlopen(req, timeout=20) as r:
                            text = r.read(1024 * 1024).decode("utf-8", errors="ignore")
                        return VDF_KEY_RE.findall(text)
                    except urllib.error.HTTPError as e:
                        if e.code in (429, 502, 503, 504) and attempt < 2:
                            time.sleep(2.0 * (attempt + 1))
                            continue
                        break
                    except Exception:
                        if attempt < 2:
                            time.sleep(1.5)
                            continue
                        break
            return []

        completed = 0
        with ThreadPoolExecutor(max_workers=workers) as ex:
            futs = {ex.submit(fetch_one, aid): aid for aid in app_ids}
            for fut in as_completed(futs):
                pairs = fut.result()
                for k, v in pairs:
                    if validate_hex_key(v):
                        found[int(k)] = v.lower()
                completed += 1
                if completed % 250 == 0 or completed == len(app_ids):
                    print(f"[ManifestHub3] Fetched {completed}/{len(app_ids)} apps, candidate keys={len(found)}", flush=True)
        return found

    def mark_processed(self, processed_app_ids: Iterable[int]) -> None:
        if not hasattr(self, "_pending_state"):
            return
        seen_shas, current = self._pending_state
        for aid in processed_app_ids:
            key = str(aid)
            if key in current:
                seen_shas[key] = current[key]
        self.state_file.write_text(
            json.dumps({"branch_shas": seen_shas, "updated_at": datetime.now(timezone.utc).isoformat()}),
            encoding="utf-8",
        )


# ---------------------------------------------------------------------------
# 3a.lol Discourse harvester (with login + attachments)
# ---------------------------------------------------------------------------

class AlolClient:
    def __init__(self, base_url: str = DEFAULT_3A_BASE, timeout: int = 20):
        self.base_url = base_url.rstrip("/")
        self.timeout = timeout
        self.cj = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.cj))
        self.logged_in = False
        self.username = ""

    def _open(self, url: str, data: Optional[dict] = None, referer: Optional[str] = None):
        full_url = url if url.startswith("http") else self.base_url + url
        # IMPORTANT: only XHR for JSON/POST endpoints. Sending X-Requested-With
        # on /uploads/* downloads makes Discourse return HTTP 400.
        is_api = data is not None or "/session" in url or ".json" in url
        headers = {"User-Agent": USER_AGENT}
        if is_api:
            headers["Accept"] = "application/json, text/plain, */*"
            headers["X-Requested-With"] = "XMLHttpRequest"
        headers["Referer"] = referer if referer else (self.base_url + "/")
        body = None
        if data is not None:
            body = urllib.parse.urlencode(data).encode("utf-8")
            headers["Content-Type"] = "application/x-www-form-urlencoded"
            csrf = self.get_csrf_token()
            if csrf:
                headers["X-CSRF-Token"] = csrf
        req = urllib.request.Request(full_url, data=body, headers=headers)
        return self.opener.open(req, timeout=self.timeout)

    def get_csrf_token(self) -> str:
        try:
            req = urllib.request.Request(
                self.base_url + "/session/csrf.json",
                headers={"User-Agent": USER_AGENT, "Accept": "application/json", "X-Requested-With": "XMLHttpRequest"},
            )
            with self.opener.open(req, timeout=self.timeout) as r:
                d = json.loads(r.read().decode("utf-8", errors="replace"))
                return d.get("csrf") or d.get("csrf_token") or ""
        except Exception:
            return ""

    def login(self, username: str, password: str) -> bool:
        # Fetch login page first to establish session cookie
        try:
            self.opener.open(urllib.request.Request(self.base_url + "/login", headers={"User-Agent": USER_AGENT, "Referer": self.base_url + "/"}), timeout=self.timeout).read()
        except Exception:
            pass
        try:
            with self._open("/session.json", data={"login": username, "password": password}) as r:
                d = json.loads(r.read().decode("utf-8", errors="replace"))
            if d.get("user") or d.get("error_type") is None and "user_id" in d:
                self.logged_in = True
                self.username = username
                return True
            if d.get("user"):
                self.logged_in = True
                self.username = username
                return True
            print(f"[3a.lol] Login failed response: {str(d)[:200]}")
            return False
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", errors="replace")[:200]
            print(f"[3a.lol] Login HTTP {e.code}: {body}")
            return False

    def get_json(self, path: str) -> Optional[dict]:
        try:
            with self._open(path) as r:
                return json.loads(r.read().decode("utf-8", errors="replace"))
        except urllib.error.HTTPError as e:
            if e.code == 429:
                print(f"[3a.lol] Rate limited (429) on {path}; sleeping 20s", flush=True)
                time.sleep(20)
            else:
                print(f"[3a.lol] HTTP {e.code} on {path}")
            return None
        except Exception as e:
            print(f"[3a.lol] Error on {path}: {e}")
            return None

    def download_lua_attachment(self, url_path: str, referer_topic_url: str) -> Optional[str]:
        """
        Download a .lua attachment (login session + Referer, XHR header omitted).
        Discourse serves valid lua as application/octet-stream; 404 means expired/deleted.
        """
        candidates = [url_path] if "/short-url/" in url_path else [url_path, "/uploads/" + Path(url_path).name]
        for candidate in candidates:
            try:
                req = urllib.request.Request(
                    candidate if candidate.startswith("http") else self.base_url + candidate,
                    headers={"User-Agent": USER_AGENT, "Referer": referer_topic_url},
                )
                with self.opener.open(req, timeout=10) as r:
                    raw = r.read(2 * 1024 * 1024)  # max 2MB
                    ctype = (r.headers.get("Content-Type") or "").lower()
                    if b"<!DOCTYPE html>" in raw[:200] or "text/html" in ctype:
                        continue
                    text = raw.decode("utf-8", errors="ignore")
                    if "addappid" in text or "setManifestid" in text or HEX64_RE.search(text):
                        return text
            except Exception:
                continue
        return None


def harvest_3alol(
    client: AlolClient,
    base_keys: Dict[int, str],
    conflicts: List[dict],
    max_topics: int = 80,
    after_date: str = "2026-09-01",
    delay_sec: float = 2.5,
    download_attachments: bool = True,
    overwrite: bool = False,
    radar_only_missing: bool = True,
    max_attachments: int = 150,
) -> dict:
    stats = {
        "searches": 0,
        "topics_scanned": 0,
        "posts_scanned": 0,
        "lua_attachments_found": 0,
        "lua_attachments_downloaded": 0,
        "added": 0,
        "updated": 0,
        "missing_app_radar": [],
    }
    # Check login status via /session/current.json
    current = client.get_json("/session/current.json")
    if current and current.get("current_user"):
        client.logged_in = True
        client.username = current["current_user"].get("username", "")
        print(f"[3a.lol] Authenticated as: {client.username}")

    queries = [
        "DenuvOwO",
        "lua文件 全DLC",
        "addappid",
        "setManifestid",
        "Depot 密钥",
    ]
    topic_ids: List[int] = []
    seen_topics: Set[int] = set()

    for q in queries:
        query = f"{q} after:{after_date}" if after_date else q
        # Up to 2 search pages (50 topics/page) to reach max_topics
        for page in (1, 2):
            if len(topic_ids) >= max_topics:
                break
            d = client.get_json(f"/search.json?q={urllib.parse.quote(query)}&page={page}")
            stats["searches"] += 1
            if d:
                ts = d.get("topics", [])
                if not ts:
                    break
                for t in ts:
                    tid = t.get("id")
                    if tid and tid not in seen_topics:
                        seen_topics.add(tid)
                        topic_ids.append(tid)
            time.sleep(delay_sec)
        if len(topic_ids) >= max_topics:
            break

    topic_ids = topic_ids[:max_topics]

    from concurrent.futures import ThreadPoolExecutor, as_completed
    import threading

    # Polite global rate limiter across workers (3 threads, minimum spacing)
    rate_lock = threading.Lock()
    last_req_ts = [0.0]

    def polite_wait() -> None:
        with rate_lock:
            elapsed = time.time() - last_req_ts[0]
            if elapsed < max(0.2, delay_sec * 0.35):
                time.sleep(max(0.2, delay_sec * 0.35) - elapsed)
            last_req_ts[0] = time.time()

    def fetch_topic_payload(tid: int) -> Optional[dict]:
        polite_wait()
        return client.get_json(f"/t/{tid}.json")

    topic_data: Dict[int, dict] = {}
    with ThreadPoolExecutor(max_workers=3) as ex:
        futs = {ex.submit(fetch_topic_payload, tid): tid for tid in topic_ids}
        for idx, fut in enumerate(as_completed(futs), 1):
            tid = futs[fut]
            try:
                d = fut.result()
                if d:
                    topic_data[tid] = d
            except Exception:
                pass
            if idx % 20 == 0 or idx == len(topic_ids):
                print(f"[3a.lol] Fetched topic payloads {idx}/{len(topic_ids)}", flush=True)

    for tid in topic_ids:
        d = topic_data.get(tid)
        if not d:
            continue
        topic_url = f"{client.base_url}/t/{tid}"
        stats["topics_scanned"] += 1
        title = d.get("title", "")
        posts = d.get("post_stream", {}).get("posts", [])
        primary_apps: Set[int] = set()
        all_quark_links: List[str] = []

        for p in posts:
            stats["posts_scanned"] += 1
            raw = p.get("raw") or html_to_text(p.get("cooked", ""))
            primary_apps.update(int(x) for x in APP_TAG_RE.findall(raw))
            for m in re.findall(r"app/(\d{3,10})", p.get("cooked", "")):
                primary_apps.add(int(m))
            if p.get("post_number") == 1:
                m = re.search(r"\b([2-9]\d{5,6})\b", title)
                if m:
                    primary_apps.add(int(m.group(1)))
            for qm in QUARK_URL_RE.findall(raw):
                full_q = f"https://pan.quark.cn/s/{qm}"
                if full_q not in all_quark_links:
                    all_quark_links.append(full_q)

        for p in posts:
            cooked = p.get("cooked") or ""
            raw = p.get("raw") or html_to_text(cooked)
            found, _ = extract_keys_from_text(raw, topic_url, primary_app_ids=primary_apps)
            a, u = merge_into(base_keys, found, topic_url, conflicts, overwrite=overwrite)
            stats["added"] += a
            stats["updated"] += u

            if download_attachments and stats["lua_attachments_found"] < max_attachments:
                attach_paths = sorted(set(LUA_ATTACHMENT_RE.findall(cooked)))
                for ap in attach_paths:
                    if stats["lua_attachments_downloaded"] >= max_attachments:
                        break
                    stats["lua_attachments_found"] += 1
                    polite_wait()
                    lua_text = client.download_lua_attachment(ap, topic_url)
                    if lua_text:
                        stats["lua_attachments_downloaded"] += 1
                        f2, _ = extract_keys_from_text(lua_text, f"{client.base_url}{ap}", primary_app_ids=primary_apps)
                        a2, u2 = merge_into(base_keys, f2, f"{client.base_url}{ap}", conflicts, overwrite=overwrite)
                        stats["added"] += a2
                        stats["updated"] += u2

        if all_quark_links and primary_apps:
            for app_id in primary_apps:
                has_any_nearby = app_id in base_keys or any((app_id + off) in base_keys for off in range(1, 6))
                if radar_only_missing and has_any_nearby:
                    continue
                stats["missing_app_radar"].append({
                    "app_id": app_id,
                    "topic_id": tid,
                    "title": title,
                    "topic_url": topic_url,
                    "quark_urls": all_quark_links,
                })

    # De-duplicate radar entries by app_id
    dedup_radar = {}
    for item in stats["missing_app_radar"]:
        dedup_radar.setdefault(item["app_id"], item)
    stats["missing_app_radar"] = sorted(dedup_radar.values(), key=lambda x: x["app_id"], reverse=True)
    return stats


# ---------------------------------------------------------------------------
# OMKY sha256 sidecar helper (used by CI & DepotKeyStore checksum verifier)
# ---------------------------------------------------------------------------

def write_sha256_sidecar(bin_path: Path) -> None:
    digest = hashlib.sha256(bin_path.read_bytes()).hexdigest()
    Path(str(bin_path) + ".sha256").write_text(digest + "\n", encoding="utf-8")


def atomic_write_bin(keys_dict: Dict[int, str], output_path: Path) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    tmp = output_path.with_suffix(".bin.tmp")
    pack_keys_to_bin(keys_dict, str(tmp))
    os.replace(tmp, output_path)


def default_local_cache_bin() -> Path:
    env_cache = os.environ.get("OMNISTEAM_CACHE_DIR")
    if env_cache:
        return Path(env_cache) / "depotkeys.bin"
    local_appdata = os.environ.get("LOCALAPPDATA")
    if local_appdata:
        return Path(local_appdata) / "OmniSteam" / "cache" / "depotkeys.bin"
    return Path.home() / ".cache" / "omnisteam" / "depotkeys.bin"


def main() -> int:
    parser = argparse.ArgumentParser(description="OmniSteam Unified Depot Key Harvester & Merger")
    sub = parser.add_subparsers(dest="command", required=True)

    # sync
    p_sync = sub.add_parser("sync", help="Harvest incremental keys and merge into depotkeys.bin")
    p_sync.add_argument("--output", default="depotkeys.bin", help="Target depotkeys.bin path")
    p_sync.add_argument("--cache-dir", default=".cache/depot_harvest", help="Persistent cache/state directory")
    p_sync.add_argument("--sources", default="maniluahub,3alol", help="Comma-separated: maniluahub,3alol")
    p_sync.add_argument("--maniluahub-max-apps", type=int, default=1500, help="Max changed ManifestHub3 apps per run (0=skip)")
    p_sync.add_argument("--maniluahub-all", action="store_true", help="Process ALL changed ManifestHub3 apps (no per-run cap)")
    p_sync.add_argument("--maniluahub-from-scratch", action="store_true", help="Ignore state cursor and re-check all branches (filtered by --maniluahub-max-apps)")
    p_sync.add_argument("--3a-max-topics", type=int, default=80, help="Max 3a.lol topics to scan per run")
    p_sync.add_argument("--3a-after", default="2026-10-01", help="Discourse after:YYYY-MM-DD filter for 3a.lol search")
    p_sync.add_argument("--3a-no-attachments", action="store_true", help="Do not download .lua attachments from 3a.lol")
    p_sync.add_argument("--3a-max-attachments", type=int, default=150, help="Max .lua attachments to download per run")
    p_sync.add_argument("--3a-delay", type=float, default=2.5, help="Delay in seconds between 3a.lol requests")
    p_sync.add_argument("--local-overlay-output", default="", help="Also write newly harvested keys to this local overlay bin (survives remote refreshes)")
    p_sync.add_argument("--overwrite", action="store_true", help="Allow overwriting existing conflicting keys")

    # import
    p_imp = sub.add_parser("import", help="Import local .lua/.txt/.vdf/.json/.zip files or folders into a depotkeys bin")
    p_imp.add_argument("paths", nargs="+", help="Files or directories to scan")
    p_imp.add_argument("--output", default="", help="Target bin path (defaults to local cache depotkeys.bin when --local-overlay or omitted without explicit path)")
    p_imp.add_argument("--local-overlay", action="store_true", help="Write merged custom keys to depotkeys_local.bin (survives remote updates)")
    p_imp.add_argument("--overlay-file", default="", help="Explicit depotkeys_local.bin path (defaults to cache dir / Steam dir)")
    p_imp.add_argument("--overwrite", action="store_true", help="Allow overwriting existing conflicting keys")

    # validate-3a
    p_val = sub.add_parser("validate-3a", help="Validate 3a.lol login and .lua attachment download access")
    p_val.add_argument("--topic", type=int, default=0, help="Optional topic ID to inspect for .lua attachments")

    args = parser.parse_args()

    if args.command == "import":
        # Target base binary
        out_path = Path(args.output) if args.output else default_local_cache_bin()
        base = unpack_bin_to_dict(str(out_path)) if out_path.exists() else {}
        # For local-overlay mode, merge new keys against the main DB so we only
        # store genuinely custom/extra entries (or overwrites) in the overlay file.
        custom_added: Dict[int, str] = {}
        conflicts: List[dict] = []
        scanned, added, updated = import_local_paths(args.paths, base, conflicts, overwrite=args.overwrite)
        print(f"[Import] Scanned {scanned} files -> new keys: {added}, updated: {updated}, conflicts skipped/resolved: {len(conflicts)}")

        if args.local_overlay:
            overlay_path = Path(args.overlay_file) if args.overlay_file else (default_local_cache_bin().parent / "depotkeys_local.bin")
            existing_overlay = unpack_bin_to_dict(str(overlay_path)) if overlay_path.exists() else {}
            # Recompute only entries that differ from original base binary on disk
            original_on_disk = unpack_bin_to_dict(str(out_path)) if out_path.exists() else {}
            # Re-parse incoming into a standalone dict to isolate what user imported
            incoming_only: Dict[int, str] = {}
            import_local_paths(args.paths, incoming_only, [], overwrite=True)
            for did, k in incoming_only.items():
                if did not in original_on_disk or original_on_disk[did] != k:
                    existing_overlay[did] = k
            atomic_write_bin(existing_overlay, overlay_path)
            print(f"[Import] Local overlay written: {overlay_path} ({len(existing_overlay)} custom keys)")
        else:
            atomic_write_bin(base, out_path)
            write_sha256_sidecar(out_path)
            print(f"[Import] Updated binary written: {out_path} ({len(base)} total keys)")

        if conflicts:
            print("Conflict details (first 10):")
            for c in conflicts[:10]:
                print(f"  depot {c['depot_id']}: {c['existing'][:12]}... vs {c['incoming'][:12]}... ({c['source']})")
        return 0

    if args.command == "validate-3a":
        client = AlolClient()
        user = os.environ.get("OMNISTEAM_3A_USER", "").strip()
        pwd = os.environ.get("OMNISTEAM_3A_PASS", "").strip()
        if not user or not pwd:
            print("ERROR: Set OMNISTEAM_3A_USER and OMNISTEAM_3A_PASS environment variables first.")
            return 1
        ok = client.login(user, pwd)
        print(f"[3a.lol] Login success: {ok}, user={client.username}")
        if not ok:
            return 2
        if args.topic:
            d = client.get_json(f"/t/{args.topic}.json?include_raw=1")
            if d:
                attach = []
                for p in d.get("post_stream", {}).get("posts", []):
                    attach.extend(LUA_ATTACHMENT_RE.findall(p.get("cooked") or ""))
                print(f"[3a.lol] Topic {args.topic} title={d.get('title')!r}, posts={d.get('posts_count')}, lua_attachments={attach}")
                for ap in sorted(set(attach))[:3]:
                    txt = client.download_lua_attachment(ap, f"{client.base_url}/t/{args.topic}")
                    print(f"  attachment {ap}: downloaded={txt is not None}, len={len(txt) if txt else 0}")
                    if txt:
                        found, _ = extract_keys_from_text(txt, ap)
                        print(f"  extracted keys: {len(found)}")
        return 0

    # sync command
    out_path = Path(args.output)
    cache_dir = Path(args.cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    base = unpack_bin_to_dict(str(out_path)) if out_path.exists() else {}
    initial_snapshot = dict(base)
    initial_total = len(base)
    conflicts: List[dict] = []
    summary = {"initial_count": initial_total}

    sources = [s.strip().lower() for s in args.sources.split(",") if s.strip()]

    if "maniluahub" in sources and args.maniluahub_max_apps != 0:
        mh = ManifestHub3Harvester(cache_dir)
        if args.maniluahub_from_scratch:
            mh.state_file.unlink(missing_ok=True)
        app_ids, _ = mh.collect_appids(max_apps=args.maniluahub_max_apps, force_all=args.maniluahub_all)
        print(f"[ManifestHub3] Selected {len(app_ids)} new/updated branches to fetch key.vdf from...")
        incoming = mh.harvest_keys_for_apps(app_ids)
        a, u = merge_into(base, incoming, "manifesthub3", conflicts, overwrite=args.overwrite)
        mh.mark_processed(app_ids)
        summary["maniluahub"] = {"apps_processed": len(app_ids), "keys_seen": len(incoming), "added": a, "updated": u}
        print(f"[ManifestHub3] Added={a}, Updated={u} from {len(incoming)} candidate keys")

    max_topics_3a = getattr(args, "3a_max_topics", 80)
    if "3alol" in sources and max_topics_3a != 0:
        after_3a = getattr(args, "3a_after", "2026-10-01")
        client = AlolClient()
        user = os.environ.get("OMNISTEAM_3A_USER", "").strip()
        pwd = os.environ.get("OMNISTEAM_3A_PASS", "").strip()
        if user and pwd:
            client.login(user, pwd)
        else:
            print("[3a.lol] No OMNISTEAM_3A_USER/PASS provided; running with public access (attachments may be restricted).")
        no_att = getattr(args, "3a_no_attachments", False)
        delay_3a = getattr(args, "3a_delay", 2.5)
        s3 = harvest_3alol(
            client,
            base,
            conflicts,
            max_topics=max_topics_3a,
            after_date=after_3a,
            delay_sec=delay_3a,
            download_attachments=not no_att,
            overwrite=args.overwrite,
            max_attachments=getattr(args, "3a_max_attachments", 150),
        )
        summary["3alol"] = {k: v for k, v in s3.items() if k != "missing_app_radar"}
        summary["3alol_missing_app_radar_count"] = len(s3["missing_app_radar"])
        radar_file = cache_dir / "missing_new_games_radar.json"
        radar_file.write_text(json.dumps(s3["missing_app_radar"], ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"[3a.lol] Topics={s3['topics_scanned']}, Attachments downloaded={s3['lua_attachments_downloaded']}/{s3['lua_attachments_found']}, Added={s3['added']}, Updated={s3['updated']}")
        print(f"[3a.lol] Missing-key new games (with Quark links only): {len(s3['missing_app_radar'])} -> {radar_file}")

    summary["final_count"] = len(base)
    summary["net_new"] = len(base) - initial_total
    summary["conflicts"] = conflicts[:200]
    summary["conflict_count"] = len(conflicts)

    report_path = cache_dir / "last_sync_report.json"
    report_path.write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"[Summary] Before={initial_total}, After={len(base)}, NetNew={len(base) - initial_total}, Conflicts={len(conflicts)}")
    print(f"[Summary] Report saved to {report_path}")

    # Always write if changed OR output missing
    old_exists = out_path.exists()
    old_bytes = out_path.read_bytes() if old_exists else b""
    tmp_path = out_path.with_suffix(".bin.candidate")
    pack_keys_to_bin(base, str(tmp_path))
    changed = (not old_exists) or (tmp_path.read_bytes() != old_bytes)
    if changed:
        os.replace(tmp_path, out_path)
    else:
        tmp_path.unlink(missing_ok=True)
    write_sha256_sidecar(out_path)
    print(f"MODIFIED={'1' if changed else '0'}")

    if args.local_overlay_output:
        overlay_path = Path(args.local_overlay_output)
        existing_overlay = unpack_bin_to_dict(str(overlay_path)) if overlay_path.exists() else {}
        # Only store keys that are genuinely new/changed compared to the main base bin
        # we started from, so the overlay stays compact and truly custom.
        delta_overlay = {did: k for did, k in base.items() if did not in initial_snapshot or initial_snapshot[did] != k}
        existing_overlay.update(delta_overlay)
        atomic_write_bin(existing_overlay, overlay_path)
        print(f"[Overlay] Added {len(delta_overlay)} custom keys to overlay {overlay_path} (total overlay={len(existing_overlay)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
