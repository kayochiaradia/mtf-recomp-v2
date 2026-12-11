"""Install explicitly selected graphics libraries after finish. Run tools/setup/run.py --vendor fsr,dlss.

The child's checkpoints keep licence acceptance and ownership across cancellation, including a stop during publication.
"""

from __future__ import annotations

import errno
import os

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


def pin(row):
    return {"commit": row["commit"], "license_sha256": row["files"][0]["sha256"]}


def report_disk(ctx, exc):
    if exc.errno == errno.ENOSPC:
        ctx.warn("vendor-space", str(exc))
    else:
        ctx.warn("vendor-destination", str(exc))


def checkpoint(ctx, record):
    saved, why = state.load(ctx.layout.state)
    if why:
        raise OSError(why)
    saved["steps"]["vendor"] = {"key": "", "record": record}
    state.save(ctx.layout.state, saved)


def foreign(ctx, name):
    ctx.warn("vendor-foreign", f"keeping the existing {name} in vendor-libs", file=name)


def recover(entry, dest, temp):
    """A consumed staging name and matching final bytes identify an interrupted rename."""
    pending = entry.pop("pending", None)
    if pending:
        name = safe_name(pending["name"])
        if not (temp / safe_name(pending["part"])).exists() and contents(dest / name) == pending["sha256"]:
            entry["files"][name] = {"sha256": pending["sha256"], "owned": True}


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
        files = [{"name": f["name"], "bytes": f["bytes"]} for f in row["files"]]
        ctx.warn("vendor-license", f"{engine.upper()} needs your acceptance of {row['license']}",
                 vendor=vendor, engine=engine, license=row["license"], license_url=row["license_url"],
                 **pin(row), files=files, total_bytes=sum(f["bytes"] for f in files))
    return hosts, selected


def install(ctx, record, row, hosts, dest, temp):
    entry = record.setdefault(row["vendor"], {"files": {}})
    files = row["files"]
    total = sum(f["bytes"] for f in files)
    if entry.get("accepted") != pin(row):
        entry["accepted"] = pin(row)
        checkpoint(ctx, record)
    recover(entry, dest, temp)
    before = {}
    for f in files:
        name = f["name"]
        before[name] = contents(dest / name)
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
            def progress(count, base=done, label=name):
                ctx.progress(done=base + count, total=total, unit="bytes", text=label)
            staged[name] = download(f, urls(row, f), hosts, temp, progress)
        done += f["bytes"]
        ctx.progress(done=done, total=total, unit="bytes", text=name)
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
                            or contents(dest / f["name"]) != f["sha256"]):
                        return False
            return True
        except (OSError, KeyError, ValueError, TypeError, AttributeError):
            return False

    def run(self, ctx: Context) -> dict:
        record = ctx.records.get(self.id, {}).get("record", {})
        try:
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
                    for row in selected:
                        try:
                            install(ctx, record, row, hosts, dest, temp)
                        except VendorFailure as exc:
                            ctx.warn(exc.code, str(exc), engine=row["engine"])
                        except OSError as exc:
                            report_disk(ctx, exc)
            finally:
                lock.release()
        except OSError as exc:
            report_disk(ctx, exc)
        except (KeyError, TypeError, ValueError, AttributeError) as exc:
            ctx.warn("vendor-metadata", f"invalid vendor manifest or receipt: {exc}")
        return record
