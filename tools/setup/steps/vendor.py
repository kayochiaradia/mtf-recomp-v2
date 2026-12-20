"""Install explicitly selected graphics libraries after finish. Run tools/setup/run.py --vendor fsr,dlss,xess.

The child's checkpoints keep licence acceptance and ownership across cancellation, including a stop during publication.
"""

from __future__ import annotations

import errno
import os
import re

from tools.setup import host, state, vendor_manifest
from tools.setup.step import Context, Step
from tools.setup.vendor_manifest import safe_name, urls
from tools.setup.vendor_transfer import VendorFailure, checked_path, digest, download


def folder(parent, name):
    path = checked_path(parent / name, directory=True)
    path.mkdir(exist_ok=True)
    return path


def contents(path):
    try:
        checked_path(path)
    except PermissionError:
        return "foreign"
    return digest(path) if path.exists() else None


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def pin(row):
    return {"commit": row["commit"], "license_sha256": row["files"][0]["sha256"]}


def report_disk(ctx, exc):
    if exc.errno in (errno.ENOSPC, getattr(errno, "EDQUOT", -1)):
        ctx.warn("vendor-space", str(exc))
    else:
        ctx.warn("vendor-destination", str(exc))


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def checkpoint(ctx, record):
    saved, why = state.load(ctx.layout.state)
    if why:
        raise OSError(why)
    saved["steps"]["vendor"] = {"key": "", "record": record}
    state.save(ctx.layout.state, saved)


def foreign(ctx, name):
    ctx.warn("vendor-foreign", f"keeping the existing {name} in vendor-libs", file=name)


# doc: docs/dev/reference/setup-steps.md#security-review
def validate_record(record):
    """Read all ownership claims before acting on one, including during removal."""
    if not isinstance(record, dict) or record.keys() - set(vendor_manifest.ENGINES.values()):
        raise ValueError("invalid vendor record")
    for entry in record.values():
        for name, receipt in entry["files"].items():
            safe_name(name)
            if type(receipt["owned"]) is not bool or not re.fullmatch("[0-9a-f]{64}", receipt["sha256"]):
                raise ValueError("invalid vendor ownership receipt")
        if pending := entry.get("pending"):
            safe_name(pending["name"])
            sha = pending["sha256"]
            if not re.fullmatch("[0-9a-f]{64}", sha) or pending["part"] not in (sha + ".part", sha + ".media.part"):
                raise ValueError("invalid pending vendor rename")


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def recover(entry, dest, temp):
    """A consumed staging name and matching final bytes identify an interrupted rename."""
    pending = entry.get("pending")
    if pending:
        name = safe_name(pending["name"])
        if not (temp / safe_name(pending["part"])).exists() and contents(dest / name) == pending["sha256"]:
            entry["files"][name] = {"sha256": pending["sha256"], "owned": True}
        del entry["pending"]


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def question(row):
    files = [{"name": f["name"], "bytes": f["bytes"]} for f in row["files"]]
    return dict(vendor=row["vendor"], engine=row["engine"], license=row["license"], license_url=row["license_url"],
                **pin(row), files=files, total_bytes=sum(f["bytes"] for f in files))


def wanted(ctx, record):
    hosts, rows = vendor_manifest.read(ctx.layout.target)
    selected = []
    for engine in ctx.options["vendor"]:
        if engine not in rows:
            ctx.warn("vendor-unavailable", f"no {engine.upper()} runtime for {ctx.layout.target}")
            continue
        row = rows[engine]
        vendor = row["vendor"]
        if record.get(vendor, {}).get("accepted") == pin(row) or vendor in ctx.options["accept_licenses"]:
            selected.append(row)
            continue
        ctx.warn("vendor-license", row["license"], **question(row))
    return hosts, selected


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def install(ctx, record, row, hosts, dest, temp, progress):
    entry = record.setdefault(row["vendor"], {"files": {}})
    files = row["files"]
    if entry.get("accepted") != pin(row):
        entry["accepted"] = pin(row)
        checkpoint(ctx, record)
    recover(entry, dest, temp)
    before = {}
    for f in files:
        name = f["name"]
        before[name] = contents(dest / name)
        if before[name] == f["sha256"] and (dest / name).stat().st_size != f["bytes"]:
            raise VendorFailure("vendor-size", f"{name} matches the digest but differs from the pinned size")
        receipt = entry["files"].get(name, {})
        if before[name] not in (None, f["sha256"]) and not (
                receipt.get("owned") and before[name] == receipt.get("sha256")):
            foreign(ctx, name)
            return

    staged = {}
    done = 0
    for f in files:
        name = f["name"]
        if before[name] != f["sha256"]:
            def advance(count, base=done, label=name):
                progress(base + count, label)
            staged[name] = download(f, urls(row, f), hosts, temp, advance)
        done += f["bytes"]
        progress(done, name)
    for name, prior in before.items():
        if contents(dest / name) != prior:
            foreign(ctx, name)
            return
    for f in files:  # licence first, then libraries; every rename has a durable receipt
        name, checksum = f["name"], f["sha256"]
        if name in staged:
            entry["pending"] = {"name": name, "part": staged[name].name, "sha256": checksum}
            checkpoint(ctx, record)
            os.replace(staged[name], dest / name)
            del entry["pending"]
            owned = True
        else:
            prior = entry["files"].get(name, {})
            owned = prior.get("owned", False) and prior.get("sha256") == checksum
        entry["files"][name] = {"sha256": checksum, "owned": owned}
        checkpoint(ctx, record)


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
def remove(ctx, record, dest, temp):
    for vendor, entry in list(record.items()):
        recover(entry, dest, temp)
        for name, receipt in list(entry["files"].items()):
            path = dest / safe_name(name)
            if receipt["owned"]:
                actual = contents(path)
                if actual == receipt["sha256"]:
                    path.unlink()
                elif actual is not None:
                    foreign(ctx, name)
            del entry["files"][name]
        del record[vendor]
        checkpoint(ctx, record)


# doc: docs/dev/reference/setup-steps.md#optional-vendor-downloads
class Vendor(Step):
    id = "vendor"
    title = "Installing optional graphics libraries"
    optional = True
    sources = ("assets/vendor-runtimes.json", "tools/setup/vendor_manifest.py", "tools/setup/vendor_transfer.py")

    def enabled(self, ctx):
        return bool(ctx.options.get("vendor") or ctx.options.get("remove_vendor"))

    def key_extra(self, ctx):
        return ctx.layout.target, ctx.options.get("vendor"), ctx.options.get("remove_vendor")

    def present(self, ctx, record):
        if ctx.options["remove_vendor"]:
            return not record
        try:
            _, rows = vendor_manifest.read(ctx.layout.target)
            dest = checked_path(ctx.layout.install / "vendor-libs", directory=True)
            for engine in ctx.options["vendor"]:
                row = rows[engine]
                entry = record.get(row["vendor"], {})
                if entry.get("pending") or entry.get("accepted") != pin(row):
                    return False
                for f in row["files"]:
                    if (entry["files"].get(f["name"], {}).get("sha256") != f["sha256"]
                            or contents(dest / f["name"]) != f["sha256"]
                            or (dest / f["name"]).stat().st_size != f["bytes"]):
                        return False
            return True
        except (OSError, KeyError, ValueError, TypeError, AttributeError):
            return False

    def run(self, ctx: Context) -> dict:
        record = {}
        try:
            record = ctx.records.get(self.id, {}).get("record", {})
            validate_record(record)
            removing = ctx.options["remove_vendor"]
            hosts, selected = (set(), []) if removing else wanted(ctx, record)
            if not (selected or removing and record):
                return record
            temp = folder(folder(ctx.layout.install, "tmp"), "vendor")
            lock = host.Lock(checked_path(temp / "setup.lock", private=True))
            if not lock.held:
                raise OSError("another vendor setup holds the installation lock")
            try:
                dest = folder(ctx.layout.install, "vendor-libs")
                if removing:
                    remove(ctx, record, dest, temp)
                else:
                    total = sum(f["bytes"] for row in selected for f in row["files"])
                    base = 0
                    for row in selected:
                        size = sum(f["bytes"] for f in row["files"])

                        def progress(count, label, offset=base, engine_size=size):
                            ctx.progress((offset + count) / total, count, engine_size, "bytes", label)

                        try:
                            install(ctx, record, row, hosts, dest, temp, progress)
                        except VendorFailure as exc:
                            ctx.warn(exc.code, str(exc), engine=row["engine"])
                        except OSError as exc:
                            report_disk(ctx, exc)
                        base += size
            finally:
                lock.release()
        except OSError as exc:
            report_disk(ctx, exc)
        except (KeyError, TypeError, ValueError, AttributeError) as exc:
            ctx.warn("vendor-metadata", f"invalid vendor manifest or receipt: {exc}")
        return record if isinstance(record, dict) else {}
