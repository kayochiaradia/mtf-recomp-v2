"""Fetch one pinned vendor file into the install's temporary folder for tools/setup/run.py --vendor.

A stopped request leaves a resumable part. Only complete, verified parts are returned to the publishing step.
"""

from __future__ import annotations

import errno
import hashlib
import http.client
import re
import shutil
import stat
import time
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

CHUNK = 64 * 1024
TIMEOUT = 15
POINTER = b"version https://git-lfs.github.com/spec/v1"


class VendorFailure(Exception):
    def __init__(self, code: str, text: str, retry: bool = False):
        super().__init__(text)
        self.code = code
        self.retry = retry


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


# doc: docs/dev/reference/setup-steps.md#security-review
def checked_path(path: Path, *, directory=False, private=False) -> Path:
    """Reject existing reparse points, special files and shared temporary inodes before opening."""
    try:
        info = path.lstat()
    except FileNotFoundError:
        return path
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    if (not kind(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or (private and info.st_nlink != 1)):
        raise OSError(errno.EACCES, "unsafe vendor path", str(path))
    return path


# doc: docs/dev/reference/setup-steps.md#security-review
def allowed(url: str, hosts: set[str]) -> None:
    addr = urlsplit(url)
    if addr.scheme != "https" or addr.netloc not in hosts:
        raise VendorFailure("vendor-http", f"refused a download outside the allowed HTTPS hosts: {addr.netloc!r}")


class Redirects(HTTPRedirectHandler):
    max_redirections = 4
    max_repeats = 2

    def __init__(self, hosts: set[str]):
        self.hosts = hosts

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        try:
            allowed(newurl, self.hosts)
        except VendorFailure:
            fp.close()
            raise
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def read_chunk(response, count):
    try:
        return response.read(count)
    except (OSError, http.client.HTTPException) as exc:
        raise VendorFailure("vendor-network", f"connection interrupted: {exc}", True) from exc


def request(opener, url, offset):
    headers = {"Accept-Encoding": "identity"}
    if offset:
        headers["Range"] = f"bytes={offset}-"
    try:
        return opener.open(Request(url, headers=headers), timeout=TIMEOUT)
    except HTTPError as exc:
        exc.close()
        if exc.code == 416 and offset:
            return None
        raise VendorFailure("vendor-http", f"download returned HTTP {exc.code}",
                            exc.code in (408, 429) or 500 <= exc.code < 600) from exc
    except (OSError, URLError, http.client.HTTPException) as exc:
        raise VendorFailure("vendor-network", f"could not connect: {exc}", True) from exc


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def receive(response, part, offset, file, progress, raw):
    size = file["bytes"]
    if response.status == 206:
        if response.headers.get("Content-Range") != f"bytes {offset}-{size - 1}/{size}":
            raise VendorFailure("vendor-http", "server returned a range different from the requested bytes")
    elif response.status == 200:
        offset = 0   # servers may ignore Range and send the entire object
    else:
        raise VendorFailure("vendor-http", f"unexpected HTTP status {response.status}")
    first = read_chunk(response, len(POINTER))
    if raw and offset == 0 and first == POINTER:
        pointer = first + read_chunk(response, 1024)
        match = re.fullmatch(rb"version https://git-lfs.github.com/spec/v1\r?\noid sha256:([0-9a-f]{64})"
                             rb"\r?\nsize (\d+)\r?\n?", pointer)
        if not match or (match[1].decode(), int(match[2])) != (file["sha256"], size):
            raise VendorFailure("vendor-hash", "LFS pointer differs from the manifest")
        return False
    # The runner cancels by killing the child. Publish each received chunk to the part immediately.
    with part.open("ab" if offset else "wb", buffering=0) as stream:
        count = offset
        chunk = first
        while chunk:
            count += len(chunk)
            if count > size:
                raise VendorFailure("vendor-size", f"{file['name']} exceeds its pinned {size} bytes")
            stream.write(chunk)
            progress(count)
            chunk = read_chunk(response, min(CHUNK, size - count + 1))
        if count != size:
            raise VendorFailure("vendor-size", f"{file['name']} has {count} of {size} bytes", True)
    return True


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def download(file, urls, hosts, temp, progress):
    opener = build_opener(Redirects(hosts))
    for index, url in enumerate(urls):
        allowed(url, hosts)
        part = checked_path(temp / (file["sha256"] + (".media.part" if index else ".part")), private=True)
        for attempt in range(3):
            offset = part.stat().st_size if part.exists() else 0
            if offset > file["bytes"]:
                part.unlink()
                offset = 0
            try:
                if offset < file["bytes"]:
                    if shutil.disk_usage(temp).free < file["bytes"] - offset:
                        raise OSError(errno.ENOSPC, f"insufficient space to stage {file['name']}")
                    response = request(opener, url, offset)
                    if response is None:
                        part.unlink(missing_ok=True)
                        raise VendorFailure("vendor-http", "server refused the resume offset", True)
                    with response:
                        if not receive(response, part, offset, file, progress, raw=index == 0):
                            break
                if digest(part) != file["sha256"]:
                    part.unlink()
                    raise VendorFailure("vendor-hash", f"{file['name']} failed its pinned SHA-256 check")
                return part
            except VendorFailure as exc:
                if not exc.retry or attempt == 2:
                    if exc.code == "vendor-size":
                        part.unlink(missing_ok=True)
                    raise
                time.sleep(0.5 * 2**attempt)
    raise VendorFailure("vendor-http", "server supplied no LFS media object")
