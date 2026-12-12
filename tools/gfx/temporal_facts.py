"""Summarise a temporal census by observed screen family, pass kind, attachment formats and extent.

Use the picture or route annotation to name a screen. The same compositor serves several cameras.
Run: uv run python tools/gfx/temporal_facts.py RUN-temporal-facts.tsv --family singles-serve --frames 5500:5531
Use --positions for each program's possible and exact inputs, bank byte intervals and resource bindings.
Use --identity for consecutive-frame object matches and the p95 object bank payload.
Use --unknown to rank unresolved vertex positions, or --details for camera and history candidates.
Stdout is TSV. Counts refer to recorded NVN draw commands. Keep the input and any saved report in the log folder.
"""

import argparse
import csv
import math
import struct
import sys
import warnings
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path

LEGACY_COLUMNS = (
    "event frame pass draw rect scissor colors color_fmt depth depth_fmt extent test write compare clear range "
    "clip blend program vs fs last_stage composite vs_banks position_banks attributes builtins "
    "position_reason geometry vb ib sampled bank address size bytes"
).split()
POSITION_COLUMNS = (
    "position_ranges position_resources position_exact_banks position_exact_attributes position_exact_builtins "
    "position_exact_reason"
).split()
_geometry = LEGACY_COLUMNS.index("geometry")
COLUMNS = LEGACY_COLUMNS[:_geometry] + POSITION_COLUMNS + LEGACY_COLUMNS[_geometry:]
HEADERS = (COLUMNS, LEGACY_COLUMNS, [c for c in LEGACY_COLUMNS if c != "position_reason"])
COMPARE = "NEVER LESS EQUAL LEQUAL GREATER NOT_EQUAL GEQUAL ALWAYS".split()
UNKNOWN = "unknown"


def mask_names(mask, prefix):
    if mask == UNKNOWN:
        return UNKNOWN
    bits = int(mask, 16)
    return "+".join(f"{prefix}{i}" for i in range(32) if bits >> i & 1) or "none"


def frames(path):
    """Deliver only presented frames. Match bank references before discarding each frame's literals."""
    rows, literals, clears = [], {}, defaultdict(list)
    number = None
    ended = False
    # Word-addressed storage banks may exceed the default 128 KiB CSV limit when encoded as hex.
    csv.field_size_limit(sys.maxsize)
    with path.open(encoding="utf-8", newline="") as f:
        table = csv.DictReader(f, delimiter="\t")
        if table.fieldnames not in HEADERS:
            raise ValueError("unexpected temporal census header")
        for r in table:
            if ended or None in r or None in r.values():
                raise ValueError(f"malformed row {table.line_num}")
            event, frame, draw = r["event"], int(r["frame"]), int(r["draw"])
            if number is not None and number != frame:
                raise ValueError("frame changed without a present")
            number = frame
            if event == "draw":
                if "position_reason" in r and (
                    not r["position_reason"] or (r["position_reason"] == "ok") != (r["position_banks"] != UNKNOWN)
                ):
                    raise ValueError(f"inconsistent position reason on row {table.line_num}")
                if "position_exact_reason" in r and (
                    not r["position_exact_reason"]
                    or (r["position_exact_reason"] == "ok") != (r["position_exact_banks"] != UNKNOWN)
                ):
                    raise ValueError(f"inconsistent exact position reason on row {table.line_num}")
                if draw != len(rows) + 1:
                    raise ValueError("missing or repeated draw")
                r["blocks"] = {}
                r["clear"] = clear_value(r, clears[r["depth"]])
                rows.append(r)
            elif event == "bank":
                if not rows or draw != len(rows) or r["pass"] != rows[-1]["pass"]:
                    raise ValueError("bank without its draw")
                bank, data = r["bank"], r["bytes"]
                if data.startswith("@"):
                    data = literals[int(data[1:]), bank]
                elif data in ("-", UNKNOWN):
                    data = None
                else:
                    data = bytes.fromhex(data)
                    size = int(r["size"])
                    if len(data) != (min(4, size) if bank == "fs.c5" else size):
                        raise ValueError("incomplete bank snapshot")
                    literals[draw, bank] = data
                rows[-1]["blocks"][bank] = (r["address"], int(r["size"]), data)
            elif event == "clear":
                clears[r["depth"]].append(r)
            elif event == "present":
                if len(rows) != draw:
                    raise ValueError("present draw count differs")
                yield frame, rows, r["colors"]
                rows, literals, clears = [], {}, defaultdict(list)
                number = None
            elif event == "end":
                if rows or clears:
                    warnings.warn(f"frame {frame} ended before present; omitting its {len(rows)} draws", stacklevel=2)
                ended = True
            else:
                raise ValueError(f"unrecognised event {event!r}")
    if not ended:
        raise ValueError("missing end row; repeat the capture through shutdown")


def clear_value(draw, clears):
    if not clears or draw["depth_fmt"] == "0" or "|" in draw["rect"] or "|" in draw["scissor"]:
        return UNKNOWN
    x, y, w, h = map(float, draw["rect"].split(","))
    sx, sy, sw, sh = map(int, draw["scissor"].split(","))
    width, height, layers = map(int, draw["extent"].split(","))
    left, right = max(0, sx, min(x, x + w)), min(width, sx + sw, max(x, x + w))
    top, bottom = max(0, sy, min(y, y + h)), min(height, sy + sh, max(y, y + h))
    if right <= left or bottom <= top:
        return UNKNOWN
    for c in reversed(clears):
        cx, cy, cw, ch = map(int, c["rect"].split(","))
        layer, count = map(int, c["geometry"].split(","))
        if cx >= right or cy >= bottom or cx + cw <= left or cy + ch <= top:
            continue
        if cx <= left and cy <= top and cx + cw >= right and cy + ch >= bottom and layer == 0 and count >= layers:
            return c["clear"]
        return UNKNOWN
    return UNKNOWN


def targets(draw):
    return {v.split(":", 1)[1] for v in draw["colors"].split(",") if v and not v.endswith(":-")}


# doc: docs/dev/reference/vk-backend.md#temporal-census
def passes(rows, window):
    """Follow each window compositor's last source writer, respecting overwrites and split-view draw order."""
    last, posts = {}, set()
    for idx, r in enumerate(rows):
        reads = set(r["sampled"].split(",")) - {"", "-"}
        if r["composite"] == "1":
            for source in reads:
                if source in last:
                    post = last[source]
                    if rows[post]["depth_fmt"] == "0" and rows[post]["sampled"]:
                        posts.add(post)
        for surface in targets(r):
            last[surface] = idx
    scenes, readers = set(), set()
    for idx in reversed(range(len(rows))):
        if targets(rows[idx]) & readers:
            scenes.add(idx)
        if idx in posts:
            readers.update(rows[idx]["sampled"].split(","))
    scene_depths = {rows[i]["depth"] for i in scenes if rows[i]["depth_fmt"] != "0"}
    composite_targets = set()
    for idx, r in enumerate(rows):
        surfaces = targets(r)
        if r["composite"] == "1":
            kind = "composite"
            composite_targets.update(surfaces)
        elif composite_targets and (
            surfaces & composite_targets or any(v.startswith(window + ":") for v in r["colors"].split(","))
        ):
            kind = "UI"
        elif not surfaces and r["depth_fmt"] != "0":
            # The documented court shadow maps have one or four D24 layers. Other depth maps stay separate.
            cascade = r["depth_fmt"] == "125" and r["extent"] in {"1024,1024,1", "1024,1024,4"}
            kind = "shadow-cascade" if cascade else "depth-only"
        elif idx in posts:
            kind = "composite"
        elif r["depth_fmt"] != "0":
            kind = "main-scene" if r["depth"] in scene_depths else "other-depth"
        else:
            kind = "other-color"
        yield kind, r


def motion(mask):
    if mask == UNKNOWN:
        return UNKNOWN
    bits = int(mask, 16)
    if bits & (1 << 7):
        return "c7-skin-candidate"
    if bits & (1 << 6):
        return "c6-object-candidate"
    if bits & (1 << 13) and not bits & ~((1 << 13) | (1 << 1)):
        return "c13-camera-candidate"
    if bits == 0:
        return "bank-free"
    if bits & (1 << 5) and not bits & ~((1 << 5) | (1 << 1)):
        return "c5-camera-candidate"
    return UNKNOWN


@dataclass
class Group:
    frames: int = 0
    draws: int = 0
    transparent: int = 0
    fullscreen_candidates: int = 0
    masks: Counter = field(default_factory=Counter)
    kinds: Counter = field(default_factory=Counter)
    depth: set = field(default_factory=set)
    programs: dict = field(default_factory=lambda: defaultdict(set))
    camera: set = field(default_factory=set)
    exposure_words: set = field(default_factory=set)
    repeat: int = 0
    same_address: int = 0
    address_candidates: int = 0
    ambiguous_address: int = 0
    objects: int = 0
    matches: set = field(default_factory=set)
    compared: int = 0


def history(g, r, previous):
    blocks = r["blocks"]
    g.objects += 1
    if previous is None:
        return
    g.repeat += 1
    compare_blocks(g, blocks, previous, ("vs.c6", "vs.c7", "vs.c13"))


def compare_blocks(g, blocks, previous, banks):
    for b in banks:
        if b not in previous or b not in blocks:
            continue
        old, new = previous[b][2], blocks[b][2]
        if not old or not new or old == new:
            continue
        # Only a changed 64-byte lane can distinguish a previous matrix from a constant or a stationary camera.
        changed = {
            old[i : i + 64]: i
            for i in range(0, min(len(old), len(new)) - 63, 64)
            if old[i : i + 64] != new[i : i + 64] and any(old[i : i + 64]) and (i == 0 or b != "vs.c5")
        }
        if changed:
            g.compared += 1
        for i in range(0, len(new) - 63, 64):
            j = changed.get(new[i : i + 64])
            if j is not None:
                g.matches.add(f"{b}[{i}]=previous[{j}]")


def perspective_candidate(block):
    """Necessary conditions for the row-major perspective VP hypothesis, checked at offset zero."""
    if not block or len(block) < 64:
        return False
    values = struct.unpack_from("<16f", block)
    if not all(map(math.isfinite, values)) or not any(values[12:15]):
        return False
    # Scale the pivot cutoff per row, so the choice of court units does not decide the test.
    rows = []
    for i in range(0, 16, 4):
        scale = max(map(abs, values[i : i + 4]))
        if scale == 0:
            return False
        rows.append([v / scale for v in values[i : i + 4]])
    for k in range(4):
        pivot = max(range(k, 4), key=lambda i: abs(rows[i][k]))
        if abs(rows[pivot][k]) < 1e-8:
            return False
        rows[k], rows[pivot] = rows[pivot], rows[k]
        for i in range(k + 1, 4):
            ratio = rows[i][k] / rows[k][k]
            for j in range(k + 1, 4):
                rows[i][j] -= ratio * rows[k][j]
    return True


def count_details(g, r):
    mask = r["position_banks"]
    resource_free = r.get("position_resources", "0") == "0"
    kind = motion(mask) if r["last_stage"] == "vertex" and resource_free else UNKNOWN
    g.kinds[kind] += 1
    signature = mask_names(mask, "c") + "/" + mask_names(r["attributes"], "a")
    if r["builtins"] not in ("0", UNKNOWN):
        names = ("VertexIndex", "InstanceIndex", "BaseVertex", "BaseInstance", "DrawIndex")
        bits = int(r["builtins"], 16)
        signature += "/" + "+".join(name for i, name in enumerate(names) if bits >> i & 1)
    g.programs[signature].add(r["vs"])
    depth_written = r["depth_fmt"] != "0" and r["test"] == "1" and r["write"] == "1"
    g.transparent += bool(int(r["blend"]) and not depth_written)
    mode, vertices, instances, direct = r["geometry"].split(",")
    g.fullscreen_candidates += (
        r["last_stage"] == "vertex"
        and resource_free
        and mask == "0"
        and r["vs_banks"] == "0"
        and direct == "direct"
        and mode in {"4", "5", "6"}
        and vertices in {"3", "4", "6"}
        and instances == "1"
    )
    fs_bank = r["blocks"].get("fs.c5")
    if fs_bank and fs_bank[2] and len(fs_bank[2]) == 4:
        g.exposure_words.add(int.from_bytes(fs_bank[2], "little"))
    for b in ("vs.c5", "vs.c13"):
        if mask != UNKNOWN and int(mask, 16) & (1 << int(b[4:])) and b in r["blocks"]:
            _, size, data = r["blocks"][b]
            if perspective_candidate(data):
                g.camera.add(f"{b}[0:64]/{size}")


def family_key(kind, r):
    return kind, r["color_fmt"] or "none", r["depth_fmt"], r["extent"]


def summary(path, family=UNKNOWN, first=1, last=None, *, details=True):
    groups, previous, last_frame = defaultdict(Group), {}, None
    previous_addresses, previous_cameras = Counter(), {}
    frame_count = 0
    for frame, rows, window in frames(path):
        if frame < first or (last is not None and frame > last):
            continue
        frame_count += 1
        current, ordinals, seen = {}, Counter(), set()
        addresses, cameras = defaultdict(list), {}
        consecutive = last_frame == frame - 1
        for kind, r in passes(rows, window):
            key = family_key(kind, r)
            g = groups[key]
            if key not in seen:
                g.frames += 1
                seen.add(key)
            g.draws += 1
            g.masks[mask_names(r["position_banks"], "c")] += 1
            compare = COMPARE[int(r["compare"])] if r["test"] == "1" else "off"
            g.depth.add("/".join((r["depth_fmt"], compare, r["write"], r["clear"])))
            if not details:
                continue
            count_details(g, r)
            view = key, r["rect"], r["scissor"]
            identity = (view, r["vb"], r["ib"], r["program"])
            ordinals[identity] += 1
            obj = identity, ordinals[identity]
            if r["depth_fmt"] != "0" and r["test"] == "1" and r["write"] == "1":
                blocks = r["blocks"]
                if consecutive:
                    history(g, r, previous.get(obj))
                current[obj] = blocks
                mask = r["position_banks"]
                used = int(mask, 16) if r["last_stage"] == "vertex" and mask != UNKNOWN else 0
                address = tuple(
                    (b, blocks[b][0]) for b in ("vs.c6", "vs.c7") if b in blocks and used & (1 << int(b[4:]))
                )
                if address:
                    addresses[view, address].append(g)
                if view not in cameras:
                    cameras[view] = blocks
                    if consecutive and view in previous_cameras:
                        compare_blocks(g, blocks, previous_cameras[view], ("vs.c5",))
        for address, owners in addresses.items():
            if not consecutive:
                continue
            for g in owners:
                g.address_candidates += 1
                if len(owners) > 1 or previous_addresses[address] > 1:
                    g.ambiguous_address += 1
                elif previous_addresses[address] == 1:
                    g.same_address += 1
        previous_addresses = Counter({a: len(v) for a, v in addresses.items()})
        previous_cameras, previous, last_frame = cameras, current, frame
    for (kind, color, depth, extent), g in sorted(groups.items()):
        row = dict(
            family=family,
            pass_kind=kind,
            color_fmt=color,
            depth_fmt=depth,
            extent=extent,
            frames=g.frames,
            draws=g.draws,
            depth_format_compare_write_clear=";".join(sorted(g.depth)),
            draws_per_frame=f"{g.draws / frame_count:.2f}",
            draws_by_position_banks=";".join(f"{k}={v}" for k, v in g.masks.most_common()),
            unknown_draws=g.masks[UNKNOWN],
            unknown_percent=f"{100 * g.masks[UNKNOWN] / g.draws:.2f}",
        )
        if not details:
            yield row
            continue
        skin, rigid = g.kinds["c7-skin-candidate"], g.kinds["c6-object-candidate"]
        yield row | dict(
            vp_candidates=";".join(sorted(g.camera)) or UNKNOWN,
            separate_view_projection=UNKNOWN,
            fs_c5_word0_range=(
                f"{min(g.exposure_words):08x}..{max(g.exposure_words):08x}" if g.exposure_words else UNKNOWN
            ),
            vertex_programs_by_banks_and_attributes=";".join(f"{k}={len(v)}" for k, v in sorted(g.programs.items())),
            draws_by_position=";".join(f"{k}={v}" for k, v in sorted(g.kinds.items())),
            skinned_candidate_fraction=f"{skin}/{g.draws}",
            object_candidate_fraction=f"{skin + rigid}/{g.draws}",
            non_scene_camera_candidate_fraction=f"{skin + rigid + g.kinds['c13-camera-candidate']}/{g.draws}",
            unknown_motion_draws=g.kinds[UNKNOWN],
            fullscreen_candidates=g.fullscreen_candidates,
            transparent_candidates=g.transparent,
            repeat_buffer_program_ordinal=f"{g.repeat}/{g.objects}",
            repeat_object_address=f"{g.same_address}/{g.address_candidates}",
            ambiguous_address_draws=g.ambiguous_address,
            changed_blocks_compared=g.compared,
            previous_matrix_candidates=";".join(sorted(g.matches)) or ("none" if g.compared else UNKNOWN),
        )


# doc: docs/dev/reference/vk-backend.md#temporal-census
def unknown_report(path, family=UNKNOWN, first=1, last=None):
    """Count each unknown once per breakdown. Program concentration uses NVN IDs across vertex variants."""
    counts = defaultdict(Counter)
    programs_by_source = Counter()
    total = draws = 0
    for frame, rows, window in frames(path):
        if frame < first or (last is not None and frame > last):
            continue
        draws += len(rows)
        for kind, r in passes(rows, window):
            if r["position_banks"] != UNKNOWN:
                continue
            total += 1
            counts["pass"][" / ".join(family_key(kind, r))] += 1
            counts["program"][r["program"]] += 1
            banks = mask_names(r["vs_banks"], "c")
            attributes = mask_names(r["attributes"], "a")
            reason = r.get("position_reason", "unrecorded")
            programs_by_source[r["program"] + "/" + r["vs"], banks, attributes, reason] += 1
            counts["vs"][r["vs"]] += 1
            counts["vs_banks"][banks] += 1
            counts["last_stage"][r["last_stage"]] += 1
            counts["attributes"][attributes] += 1
            counts["reason"][reason] += 1
            oversized = any(b.startswith("vs.") and size > 8192 for b, (_, size, _) in r["blocks"].items())
            counts["recorded_vs_range_over_8KiB"]["yes" if oversized else "no"] += 1
    if not draws:
        return

    def row(section, key, n, banks="", attributes="", reason=""):
        percent = 100 * n / total if total else 0
        return dict(
            family=family,
            breakdown=section,
            value=key,
            unknown_draws=n,
            percent=f"{percent:.2f}",
            vs_banks=banks,
            attributes=attributes,
            position_reason=reason,
        )

    yield row("total", "all", total)
    covered = programs = 0
    for _, n in counts["program"].most_common():
        covered += n
        programs += 1
        if covered * 10 >= total * 9:
            break
    yield row("programs_for_90_percent", str(programs), covered)
    for section, counter in counts.items():
        for key, n in counter.most_common():
            yield row(section, key, n)
    for (pair, banks, attributes, reason), n in programs_by_source.most_common():
        yield row("program/vs", pair, n, banks, attributes, reason)


# doc: docs/dev/reference/vk-backend.md#temporal-census
def position_report(path, family=UNKNOWN, first=1, last=None):
    """Group identical input sets by program/VS. Older captures contain only the exact evaluator's result."""
    signatures = Counter()
    fields = ["program", "vs", "position_banks", "attributes", "builtins", "position_reason", *POSITION_COLUMNS]
    for frame, rows, _ in frames(path):
        if frame < first or (last is not None and frame > last):
            continue
        for r in rows:
            if "position_ranges" not in r:
                r = r | dict(
                    position_exact_banks=r["position_banks"],
                    position_exact_attributes=r["attributes"],
                    position_exact_builtins=r["builtins"],
                    position_exact_reason=r.get("position_reason", "unrecorded"),
                    position_banks="unrecorded",
                    attributes="unrecorded",
                    builtins="unrecorded",
                    position_reason="unrecorded",
                )
            signatures[tuple(r.get(k, "unrecorded") for k in fields)] += 1
    for signature, count in signatures.most_common():
        row = dict(zip(fields, signature, strict=True))
        extra = "unrecorded" if row["position_banks"] == "unrecorded" else UNKNOWN
        if row["position_reason"] == row["position_exact_reason"] == "ok":
            extra = format(int(row["position_banks"], 16) & ~int(row["position_exact_banks"], 16), "x")
        yield dict(family=family, draws=count, **row, extra_banks=extra)


def object_bytes(r):
    """Bytes to copy per draw, including fixed supplemental ranges with no bank metadata row."""
    if "position_ranges" not in r:
        return None
    total = 0
    for interval in r["position_ranges"].split(","):
        bank, span = interval.split("=")
        if bank in ("c0", "c1", "c5"):
            continue
        block = r["blocks"].get("vs." + bank)
        if span == "*":
            if not block:
                return None
            total += block[1]
        else:
            start, end = map(int, span.split(".."))
            if not 0 <= start < end or (block and end > block[1]):
                return None
            total += end - start
    return total


def object_draws(rows, window):
    pass_order, triple_order = Counter(), Counter()
    for kind, r in passes(rows, window):
        p = r["pass"]
        triple = r["vb"], r["ib"], r["program"]
        pass_order[p] += 1
        triple_order[p, triple] += 1
        if kind != "main-scene" or r["test"] != "1" or r["write"] != "1" or r["last_stage"] != "vertex":
            continue
        mask = r["position_banks"]
        banks = [f"vs.c{b}" for b in (6, 7, 13) if mask != UNKNOWN and int(mask, 16) & (1 << b)]
        if not banks:
            continue
        address = tuple((b, r["blocks"][b][0]) for b in banks) if all(b in r["blocks"] for b in banks) else None
        buffer_key = triple, triple_order[p, triple]
        family = family_key(kind, r)
        geometry = r["geometry"]
        keys = {
            "bank-address": address,
            "buffers-program-ordinal": buffer_key,
            "program-pass-ordinal": (r["program"], pass_order[p]),
            "buffers-family-geometry": (buffer_key, family, geometry),
        }
        yield r["rect"].split("|")[0], keys, (r["program"], geometry.split(",")[1], family), object_bytes(r)


# doc: docs/dev/reference/vk-backend.md#object-history
def identity_report(path, family=UNKNOWN, first=1, last=None):
    stats = defaultdict(Counter)
    previous, last_frame = {}, None
    payloads, complete, pairs = [], True, 0
    for frame, rows, window in frames(path):
        if frame < first or (last is not None and frame > last):
            continue
        current = defaultdict(lambda: defaultdict(list))
        payload = 0
        for view, keys, signature, size in object_draws(rows, window):
            complete &= size is not None
            payload += size or 0
            for label, key in keys.items():
                current[label][view, key].append(signature)
        payloads.append(payload)
        if last_frame == frame - 1:
            pairs += 1
            for label, groups in current.items():
                s = stats[label]
                for scoped, owners in groups.items():
                    n = len(owners)
                    s["draws"] += n
                    if scoped[1] is None:
                        continue
                    old = previous.get(label, {}).get(scoped, ())
                    s["unique"] += n == 1
                    s["matched"] += n if old else 0
                    if n == len(old) == 1:
                        s["unambiguous"] += 1
                        for i, field_name in enumerate(("program", "count", "pass")):
                            s[field_name] += old[0][i] == owners[0][i]
                        s["plausible"] += old[0] == owners[0]
        previous, last_frame = current, frame
    for label, s in stats.items():
        yield dict(
            family=family, candidate=label, pairs=pairs, draws=s["draws"], matched=s["matched"],
            matched_percent=f"{100 * s['matched'] / s['draws']:.2f}", unique=s["unique"],
            unique_percent=f"{100 * s['unique'] / s['draws']:.2f}", unambiguous=s["unambiguous"],
            same_program=s["program"], same_count=s["count"], same_pass_family=s["pass"], plausible=s["plausible"],
            p95_frame_bytes=sorted(payloads)[math.ceil(0.95 * len(payloads)) - 1] if complete else "unrecorded",
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("trace", type=Path)
    parser.add_argument("--family", default=UNKNOWN, help="screen identified in this frame interval")
    parser.add_argument("--frames", default="1:", help="inclusive FIRST:LAST (empty LAST means through shutdown)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--identity", action="store_true", help="compare object keys on consecutive solid scene draws")
    mode.add_argument("--unknown", action="store_true", help="rank draws with unresolved VS position sources")
    mode.add_argument("--positions", action="store_true", help="compare possible and exact vertex inputs per program")
    mode.add_argument("--details", action="store_true", help="include motion, camera and history candidates")
    args = parser.parse_args()
    try:
        start, end = args.frames.split(":")
        first, last = int(start), int(end) if end else None
        if first < 1 or (last is not None and last < first):
            raise ValueError("invalid frame interval")
        interval = args.trace, args.family, first, last
        if args.identity:
            rows = list(identity_report(*interval))
        elif args.positions:
            rows = list(position_report(*interval))
        elif args.unknown:
            rows = list(unknown_report(*interval))
        else:
            rows = list(summary(*interval, details=args.details))
        if not rows:
            raise ValueError("no presented draws in the selected interval")
        writer = csv.DictWriter(sys.stdout, rows[0], delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    except (ValueError, IndexError, KeyError, OSError, csv.Error) as e:
        parser.exit(1, f"{args.trace}: {e}\n")


if __name__ == "__main__":
    main()
