#!/usr/bin/env python3
"""Check configured SDK/toolchain sources without installing anything."""
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import socket
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def sources():
    tools = json.loads((ROOT / "tools/manifest.json").read_text(encoding="utf-8"))["tools"]
    compilers = {"sdcc"}
    for path in (ROOT / "targets").rglob("*.json"):
        data = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            continue
        sdk = data.get("sdk") or {}
        if sdk.get("url"):
            rev = sdk.get("commit") or sdk.get("rev")
            yield sdk["url"], rev or ("HEAD" if sdk.get("kind") == "git" else "")
        chain = data.get("toolchain") or {}
        compilers.add(chain.get("tool"))
        for archive in chain.get("download", {}).values():
            yield archive["url"], ""
    for tool in tools:
        if tool["name"] in compilers:
            yield tool["url"], ""


class TrackHost(urllib.request.BaseHandler):
    # urllib wraps socket errors without the URL of the failing redirect.
    def http_request(self, request):
        self.host = request.host
        return request

    https_request = http_request


def fetch(url, timeout, read):
    for delay in (0, 1, 2):
        if delay:
            time.sleep(delay)
        tracker = TrackHost()
        try:
            with urllib.request.build_opener(tracker).open(url, timeout=timeout) as response:
                return read(response)
        except urllib.error.URLError as error:
            if not isinstance(error.reason, socket.gaierror):
                raise
            if delay == 2:
                raise OSError(f"DNS {tracker.host} (3 attempts): {error.reason}") from error


def probe(item):
    url, rev = item
    try:
        if rev and len(rev) != 40:
            refs = ["HEAD"] if rev == "HEAD" else ["refs/heads/" + rev, "refs/tags/" + rev]
            result = subprocess.run(
                ["git", "ls-remote", "--exit-code", url, *refs],
                capture_output=True, timeout=30, env=dict(os.environ, GIT_TERMINAL_PROMPT="0"))
            if result.returncode == 2:
                return "MISSING REF"
            return "OK" if result.returncode == 0 else "UNKNOWN git"
        if rev:
            if not url.startswith("https://github.com/"):
                return "UNKNOWN commit"
            api = "https://api.github.com/repos/" + url.split("github.com/")[1].removesuffix(".git")
            commit = fetch(api + "/commits/" + rev, 20, json.load)
            return "OK" if commit["sha"] == rev else "WRONG COMMIT"
        request = urllib.request.Request(url, headers={"Range": "bytes=0-63", "User-Agent": "GlitchIDE-audit"})
        prefix = fetch(request, 25, lambda response: response.read(64))
        if prefix.startswith((b"PK\x03\x04", b"\xfd7zXZ\x00", b"BZh", b"\x1f\x8b")):
            return "OK"
        return "UNKNOWN non-archive response"
    except urllib.error.HTTPError as error:
        return ("MISSING " if error.code in (404, 410) else "UNKNOWN HTTP ") + str(error.code)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        return "UNKNOWN " + str(error)


def check_source(item):
    url, rev = item
    primary = probe(item)
    base = "https://developer.arm.com/-/media/Files/downloads/gnu/15.2.rel1/binrel/"
    if not url.startswith(base):
        return [(primary, url, rev)]
    direct = "https://armkeil.blob.core.windows.net/developer/files/downloads/gnu/15.2.rel1/binrel/" + url[len(base):]
    return [(primary, url, rev), (probe((direct, "")), direct, "(direct)")]


if __name__ == "__main__":
    items = sorted(set(sources()))
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        results = list(pool.map(check_source, items))
    confirmed = 0
    for checks in results:
        for result, url, rev in checks:
            print(result, url, rev)
        confirmed += any(result == "OK" for result, _, _ in checks)
    print(f"{confirmed}/{len(items)} sources reachable via at least one URL")
    raise SystemExit(int(confirmed != len(items)))
