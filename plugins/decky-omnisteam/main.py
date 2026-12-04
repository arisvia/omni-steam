# OmniSteam Decky Loader backend.
#
# Decky Loader loads this file as a Python plugin (class Plugin). All manager
# HTTP traffic happens here instead of in the CEF browser context, which
# blocks cross-origin fetch() calls to the local manager (CORS/Origin).
#
# Only the Python stdlib is used: Decky ships aiohttp/requests, but their
# versions are not under our control, so urllib is the stable choice.
import asyncio
import json
import os
import urllib.error
import urllib.request
from urllib.parse import urlparse

try:
    import decky  # type: ignore

    logger = decky.logger
except Exception:  # local dev / CI without the decky module
    import logging

    logging.basicConfig(level=logging.INFO)
    logger = logging.getLogger("decky-omnisteam")

DEFAULT_URL = "http://127.0.0.1:8080"
HTTP_TIMEOUT = 5  # seconds, applies to every manager request
LOOPBACK_HOSTS = {"127.0.0.1", "localhost", "::1"}


def _settings_dir():
    return os.environ.get("DECKY_PLUGIN_SETTINGS_DIR") or os.path.expanduser(
        "~/.config/decky-omnisteam"
    )


def _settings_path():
    return os.path.join(_settings_dir(), "settings.json")


def _load_settings():
    settings = {"url": DEFAULT_URL, "token": ""}
    try:
        with open(_settings_path(), "r", encoding="utf-8") as f:
            stored = json.load(f)
        if isinstance(stored, dict):
            url = stored.get("url")
            token = stored.get("token")
            if isinstance(url, str) and url:
                settings["url"] = url
            if isinstance(token, str):
                settings["token"] = token
    except FileNotFoundError:
        pass
    except Exception as e:
        logger.warning("Failed to read settings.json: %s", e)
    return settings


def _validate_url(url):
    """Loopback-only guard: the plugin must never be pointed at LAN hosts."""
    if not isinstance(url, str) or not (
        url.startswith("http://") or url.startswith("https://")
    ):
        return "URL must start with http:// or https://"
    host = urlparse(url).hostname
    if host not in LOOPBACK_HOSTS:
        return "Only loopback hosts are allowed (127.0.0.1, localhost, [::1])"
    return None


def _http_request(method, path, payload=None):
    """Blocking manager request; always run inside an executor."""
    settings = _load_settings()
    base = settings["url"].rstrip("/")
    req = urllib.request.Request(base + path, method=method)
    req.add_header("Accept", "application/json")
    if settings["token"]:
        req.add_header("X-Omni-Token", settings["token"])
    data = None
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, data=data, timeout=HTTP_TIMEOUT) as resp:
            body = resp.read().decode("utf-8", errors="replace")
            status = resp.status
    except urllib.error.HTTPError as e:
        # Carry the status AND body back so the frontend can react (401 ->
        # "token required" hint) instead of a generic failure.
        body = e.read().decode("utf-8", errors="replace")
        try:
            parsed = json.loads(body)
        except Exception:
            parsed = body
        return {"success": False, "status": e.code, "body": parsed}
    except Exception as e:
        logger.warning("Manager request %s %s failed: %s", method, path, e)
        return {"success": False, "error": str(e)}
    try:
        parsed = json.loads(body)
    except Exception:
        parsed = body
    return {"success": True, "status": status, "body": parsed}


class Plugin:
    async def _request(self, method, path, payload=None):
        # urllib is blocking; keep Decky's event loop responsive.
        loop = asyncio.get_event_loop()
        return await loop.run_in_executor(
            None, lambda: _http_request(method, path, payload)
        )

    async def get_scripts(self):
        result = await self._request("GET", "/api/scripts")
        if result["success"] and isinstance(result.get("body"), list):
            return {
                "success": True,
                "scripts": result["body"],
                "status": result["status"],
            }
        if result["success"]:
            return {
                "success": False,
                "scripts": [],
                "status": result["status"],
                "error": "Unexpected /api/scripts payload",
            }
        return {
            "success": False,
            "scripts": [],
            "status": result.get("status", 0),
            "error": result.get("error", "HTTP %s" % result.get("status", 0)),
            "body": result.get("body"),
        }

    async def get_status(self):
        return await self._request("GET", "/api/status")

    async def unlock_app(self, app_id: int):
        try:
            app_id = int(app_id)
        except (TypeError, ValueError):
            return {"success": False, "error": "Invalid appId"}
        if app_id <= 0:
            return {"success": False, "error": "Invalid appId"}
        return await self._request("POST", "/api/unlock", {"appId": app_id})

    async def backup_app(self, app_id: int):
        try:
            app_id = int(app_id)
        except (TypeError, ValueError):
            return {"success": False, "error": "Invalid appId"}
        if app_id <= 0:
            return {"success": False, "error": "Invalid appId"}
        return await self._request("POST", "/api/cloud/backup", {"appId": app_id})

    async def get_settings(self):
        settings = _load_settings()
        return {"success": True, "url": settings["url"], "token": settings["token"]}

    async def set_settings(self, url: str, token: str):
        error = _validate_url(url)
        if error:
            return {"success": False, "error": error}
        if not isinstance(token, str):
            token = ""
        settings = {"url": url.rstrip("/"), "token": token}
        try:
            os.makedirs(_settings_dir(), exist_ok=True)
            with open(_settings_path(), "w", encoding="utf-8") as f:
                json.dump(settings, f)
        except Exception as e:
            logger.warning("Failed to persist settings.json: %s", e)
            return {"success": False, "error": str(e)}
        return {"success": True, "url": settings["url"], "token": settings["token"]}

    async def _main(self):
        logger.info("OmniSteam Decky backend loaded")

    async def _unload(self):
        logger.info("OmniSteam Decky backend unloaded")