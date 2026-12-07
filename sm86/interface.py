"""The per-shader description the Vulkan back end (phase 5c) reads beside the SPIR-V: `<key>.json`.

Why: the SPIR-V says what it declares but not where the console keeps it (which constant word holds a texture's
handle, which bank-0 word a storage buffer's address), nor the draw-time state its GLSL assumed. This file is the
contract; docs/dev/reference/sm86-interface.md describes every field and the key. Bump FORMAT when a field changes
meaning, so a back end refuses a description it does not know.
"""

from __future__ import annotations

from sm86.front.container import Shader
from sm86.front.program import Sph
from sm86.glsl import Options
from sm86.glsl.attrs import DROPPED_OUTPUTS, GS_INPUT_VERTICES, PATCH_LOCATION_TOP
from sm86.glsl.builder import Builder
from sm86.glsl.head import SPEC_POINT_SIZE, interp

# doc: docs/dev/reference/sm86-interface.md
FORMAT = 1
# Options a description records as assumed: chosen without the draw's state (docs/dev/reference/sm86-interface.md)
ASSUMED = {"geometry": ("gs_input",), "tess_eval": ("tess_domain", "tess_spacing", "tess_winding")}


def _io(b: Builder) -> dict:
    st = b.stage
    inputs = []
    for a in sorted(b.in_attrs):
        entry = {"location": a, "generic": a}
        if st == "fragment" and b.sph:
            entry["interpolation"] = (interp(b, a).strip() or "smooth")
        inputs.append(entry)
    if st == "fragment":
        outputs = [{"location": t, "target": t} for t in sorted(b.out_attrs)]
    else:
        outputs = [{"location": a, "generic": a} for a in sorted(b.out_attrs)]
    out = {"inputs": inputs, "outputs": outputs, "builtins_written": sorted(b.builtins_out)}
    if b.clip:
        out["clip_distances"] = b.clip
    if b.patch_in or b.patch_out:
        out["patch"] = [{"location": PATCH_LOCATION_TOP - k, "patch_generic": k,
                         "direction": "out" if k in b.patch_out else "in"}
                        for k in sorted(b.patch_in | b.patch_out)]  # fmt: skip
    if b.dropped:
        out["dropped_outputs"] = [{"address": f"{a:#x}", "why": DROPPED_OUTPUTS[a]} for a in sorted(b.dropped)]
    return out


def _stage_state(shader: Shader, sph: Sph | None, b: Builder, opts: Options) -> dict:
    st = b.stage
    if st == "compute":
        x, y, z, smem = shader.compute_shape
        return {"workgroup": [x, y, z], "shared_bytes": smem}
    if sph is None:
        return {}
    out: dict = {"local_memory_bytes": sph.local_memory_bytes}
    if st == "fragment":
        out.update({"targets_mask": f"{sph.omap_targets:#x}", "writes_depth": sph.omap_depth,
                    "writes_sample_mask": sph.omap_sample_mask, "kills": sph.kills})  # fmt: skip
    elif st == "geometry":
        # output_streams: the header's stream mask (word 0 bits 28..31, Ryujinx StreamOutMask): the vertex streams the
        # program emits to; transform feedback itself is the draw's state in NVN, not the program's
        out.update({"input_topology": opts.gs_input, "input_vertices": GS_INPUT_VERTICES[opts.gs_input],
                    "passthrough": sph.gs_passthrough, "invocations": sph.gs_invocations,
                    "output_topology": sph.gs_topology, "max_vertices": sph.gs_max_vertices,
                    "output_streams": sph.words[0] >> 28})  # fmt: skip
        if b.viewport_fanout:
            out["viewport_mask_fanout"] = b.viewport_fanout
            # copy k of the mask goes to layer k too when the program writes no layer (translate.passthrough_main)
            out["layer_is_viewport"] = "Layer" not in b.pt_written
    elif st == "tess_control":
        out["output_vertices"] = sph.words[2] >> 24
    elif st == "tess_eval":
        out.update({"domain": opts.tess_domain, "spacing": opts.tess_spacing, "winding": opts.tess_winding})
    return out


def describe(shader: Shader, sph: Sph | None, b: Builder, opts: Options, needs: list[str], structured: bool,
             spv_bytes: int) -> dict:  # fmt: skip
    st = b.stage
    spec: dict = {"options": {k: getattr(opts, k) for k in ASSUMED.get(st, ())},
                  "assumed": list(ASSUMED.get(st, ()))}  # fmt: skip
    if st == "vertex":
        spec["constants"] = [{"id": SPEC_POINT_SIZE, "name": "POINT_SIZE", "type": "float", "default": 1.0,
                              "means": "the draw's point size (NVN state), written before the program runs"}]
    return {
        "format": FORMAT,
        "key": shader.key,
        "stage": st,
        "entry": "main",
        "set": 0,
        "bindings": b.bindings,
        "bindless": any(x.get("bindless") for x in b.bindings),
        "io": _io(b),
        "state": _stage_state(shader, sph, b, opts),
        "specialization": spec,
        "needs": sorted(set(needs) | b.needs),
        "structured": structured,
        "spirv_bytes": spv_bytes,
    }
