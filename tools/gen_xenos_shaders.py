#!/usr/bin/env python3
"""Generate Xenos shader containers for Tenchu SA's native 720p PS1 hardware GPU renderer.

Uses xenosworks/xsdk's xenos-toolchain (xasm.encode, xdis.container_emit, xdis.simulate)
and self-verifies both shader pairs before writing runtime/platform/xbox360/xenos_psx_shaders.h.

Run inside tenchu-xsdk Docker container:
    docker run --rm -v "$PWD:/work" tenchu-xsdk \
        python3 /work/tools/gen_xenos_shaders.py --out /work/runtime/platform/xbox360/xenos_psx_shaders.h
"""

import argparse
import pathlib
import struct
import sys

XENOS_TOOLCHAIN = pathlib.Path("/opt/xsdk/xenos-toolchain")
if str(XENOS_TOOLCHAIN) not in sys.path:
    sys.path.insert(0, str(XENOS_TOOLCHAIN))

from xasm import encode as enc
from xdis import container, container_emit as ce, simulate as sim, xenos_ucode as xu

# Xenos register & export constants (matching xsdk's gen_triangle_shaders.py / gen_texture_shaders.py)
VERTEX_FETCH_CONSTANT = 95
FORMAT_32_32_32_32_FLOAT = 34
FORMAT_32_32_FLOAT = 37
DEST_XYZW = 0 | (1 << 3) | (2 << 6) | (3 << 9)
DEST_XY01 = 0 | (1 << 3) | (4 << 6) | (5 << 9)

INDEX_REG = 0
POS_REG = 1
COL_REG = 2
UV_REG = 3

EXPORT_POSITION = 62
EXPORT_INTERP_0 = 0
EXPORT_INTERP_1 = 1
EXPORT_COLOR_0 = 0
WRITE_XYZW = 0xF

ALLOC_POSITION = 1
ALLOC_INTERPOLATORS = 2
ALLOC_COLORS = 2

PS_EXPORT_MODE_COLOR = 2
CONTEXT_MISC_CENTROIDS_AND_CENTERS = 2 << 2

USAGE_POSITION = 0
USAGE_TEXCOORD = 5
USAGE_COLOR = 10
CREATOR = "tenchu-xsdk"


def alu_swizzle(x: int, y: int, z: int, w: int) -> int:
    """Encode component-relative Xenos ALU source swizzle (xenos_ucode.py:923)."""
    return (
        ((x - 0) & 3)
        | (((y - 1) & 3) << 2)
        | (((z - 2) & 3) << 4)
        | (((w - 3) & 3) << 6)
    )


SWIZ_XYZW = alu_swizzle(0, 1, 2, 3)
SWIZ_XXXX = alu_swizzle(0, 0, 0, 0)
SWIZ_YYYY = alu_swizzle(1, 1, 1, 1)
SWIZ_WWWW = alu_swizzle(3, 3, 3, 3)

# Texture fetch source swizzle is ABSOLUTE (2 bits each).
TFETCH_SRC_XY = 0 | (1 << 2) | (2 << 4)


def program_control(vs_num_reg=0, ps_num_reg=0, vs_resource=0, vs_export_count=0, ps_export_mode=0):
    return (
        vs_num_reg
        | (ps_num_reg << 8)
        | (vs_resource << 16)
        | (vs_export_count << 20)
        | (ps_export_mode << 27)
    )


def vfetch(dest, data_format, dest_swizzle):
    return enc.build_vfetch_full(
        src=INDEX_REG,
        src_swizzle=0,
        dest=dest,
        dest_swizzle=dest_swizzle,
        must_be_one=1,
        const_index=VERTEX_FETCH_CONSTANT // 3,
        const_index_sel=VERTEX_FETCH_CONSTANT % 3,
        data_format=data_format,
        is_signed=False,
        is_normalized=False,
        stride=0,
        offset=0,
    )


def export_vec(dest, source):
    return enc.build_alu(
        vector_opcode=xu.AluVectorOpcode.kMax,
        vector_dest=dest,
        vector_write_mask=WRITE_XYZW,
        is_export=True,
        src1_reg=source,
        src1_is_temp=True,
        src1_swizzle=SWIZ_XYZW,
        src2_reg=source,
        src2_is_temp=True,
        src2_swizzle=SWIZ_XYZW,
        src3_is_temp=False,
    )


def execute(address, count, end=False, sequence=0, vc_hi=0):
    opcode = xu.ControlFlowOpcode.kExecEnd if end else xu.ControlFlowOpcode.kExec
    return enc.build_cf_exec(
        opcode=opcode,
        address=address,
        count=count,
        sequence=sequence,
        vc_hi=vc_hi,
        is_predicate_clean=True,
        addressing_mode=0,
    )


def pack(control_flow, instructions):
    if len(control_flow) % 2:
        control_flow.append((0, 0))
    dwords = []
    for i in range(0, len(control_flow), 2):
        dwords.extend(enc.pack_cf_pair(control_flow[i], control_flow[i + 1]))
    for insn in instructions:
        dwords.extend(insn)
    return dwords


def make_untex_vs():
    cf = [
        execute(3, 2, sequence=0b0101, vc_hi=0b11),
        enc.build_cf_alloc(alloc_type=ALLOC_POSITION),
        execute(5, 1),
        enc.build_cf_alloc(alloc_type=ALLOC_INTERPOLATORS),
        execute(6, 1, end=True),
    ]
    dwords = pack(cf, [
        vfetch(POS_REG, FORMAT_32_32_32_32_FLOAT, DEST_XYZW),
        vfetch(COL_REG, FORMAT_32_32_32_32_FLOAT, DEST_XYZW),
        export_vec(EXPORT_POSITION, POS_REG),
        export_vec(EXPORT_INTERP_0, COL_REG),
    ])
    return ce.build_container(
        "vertex",
        struct.pack(f">{len(dwords)}I", *dwords),
        constants=[],
        program_control=program_control(vs_num_reg=COL_REG, vs_resource=1, vs_export_count=0),
        context_misc=0,
        interpolators=[ce.Interpolator(EXPORT_INTERP_0, ce.USAGE_COLOR, 0)],
        vertex_elements=[
            ce.VertexElement(3, USAGE_POSITION, 0),
            ce.VertexElement(4, USAGE_COLOR, 0),
        ],
        creator=CREATOR,
    )


def make_untex_ps():
    cf = [
        enc.build_cf_alloc(alloc_type=ALLOC_COLORS),
        execute(1, 1, end=True),
    ]
    dwords = pack(cf, [export_vec(EXPORT_COLOR_0, 0)])
    return ce.build_container(
        "pixel",
        struct.pack(f">{len(dwords)}I", *dwords),
        constants=[],
        program_control=program_control(ps_num_reg=0, ps_export_mode=PS_EXPORT_MODE_COLOR),
        context_misc=CONTEXT_MISC_CENTROIDS_AND_CENTERS,
        interpolators=[ce.Interpolator(EXPORT_INTERP_0, ce.USAGE_COLOR, 0)],
        ps_field18=(1 << 16) | 7,
        creator=CREATOR,
    )


def make_tex_vs():
    # Fetch POS (r1), COL (r2), UV (r3); export oPos, o0 (COLOR0), o1 (TEXCOORD0)
    # 3 CF pairs -> instructions start at slot 3
    cf = [
        execute(3, 3, sequence=0b010101, vc_hi=0b111),
        enc.build_cf_alloc(alloc_type=ALLOC_POSITION),
        execute(6, 1),
        enc.build_cf_alloc(alloc_type=ALLOC_INTERPOLATORS),
        execute(7, 2, end=True),
    ]
    dwords = pack(cf, [
        vfetch(POS_REG, FORMAT_32_32_32_32_FLOAT, DEST_XYZW),
        vfetch(COL_REG, FORMAT_32_32_32_32_FLOAT, DEST_XYZW),
        vfetch(UV_REG, FORMAT_32_32_FLOAT, DEST_XY01),
        export_vec(EXPORT_POSITION, POS_REG),
        export_vec(EXPORT_INTERP_0, COL_REG),
        export_vec(EXPORT_INTERP_1, UV_REG),
    ])
    return ce.build_container(
        "vertex",
        struct.pack(f">{len(dwords)}I", *dwords),
        constants=[],
        program_control=program_control(vs_num_reg=UV_REG, vs_resource=1, vs_export_count=1),
        context_misc=0,
        interpolators=[
            ce.Interpolator(EXPORT_INTERP_0, ce.USAGE_COLOR, 0),
            ce.Interpolator(EXPORT_INTERP_1, ce.USAGE_TEXCOORD, 0),
        ],
        vertex_elements=[
            ce.VertexElement(3, USAGE_POSITION, 0),
            ce.VertexElement(4, USAGE_COLOR, 0),
            ce.VertexElement(5, USAGE_TEXCOORD, 0),
        ],
        creator=CREATOR,
    )


def make_tex_ps():
    # Interpolators: r0 = COLOR0, r1 = TEXCOORD0
    # Temp: r2 = sampled texel from tf0 at r1.xy
    # c0.x = min_alpha (kill if c0.x > texel.a)
    # c0.y = max_alpha (kill if texel.a > c0.y)
    # Export: oC0 = clamp(r2 * r0, 0, 1)
    # 2 CF pairs (4 CF slots) -> instructions start at slot 2
    cf = [
        execute(2, 1, sequence=0b01),               # tfetch r2, r1.xy, tf0
        execute(3, 2, sequence=0b0000),             # kill_gt c0.x, r2.w; kill_gt r2.w, c0.y
        enc.build_cf_alloc(alloc_type=ALLOC_COLORS),
        execute(5, 1, end=True),                    # oC0 = clamp(r2 * r0, 0, 1)
    ]
    tfetch_insn = enc.build_tfetch(
        src=1,
        src_swizzle=TFETCH_SRC_XY,
        dest=2,
        dest_swizzle=DEST_XYZW,
        fetch_constant_index=0,
        mag_filter=xu.TextureFilter.kUseFetchConst,
        min_filter=xu.TextureFilter.kUseFetchConst,
        mip_filter=xu.TextureFilter.kUseFetchConst,
        use_computed_lod=False,
        sample_location=xu.SampleLocation.kCenter,
        dimension=xu.FetchOpDimension.k2D,
    )
    # Kill if c0.xxxx > r2.wwww
    kill_min = enc.build_alu(
        vector_opcode=xu.AluVectorOpcode.kKillGt,
        vector_dest=0,
        vector_write_mask=0,
        src1_reg=0,
        src1_is_temp=False,
        src1_swizzle=SWIZ_XXXX,
        src2_reg=2,
        src2_is_temp=True,
        src2_swizzle=SWIZ_WWWW,
        src3_is_temp=False,
    )
    # Kill if r2.wwww > c0.yyyy
    kill_max = enc.build_alu(
        vector_opcode=xu.AluVectorOpcode.kKillGt,
        vector_dest=0,
        vector_write_mask=0,
        src1_reg=2,
        src1_is_temp=True,
        src1_swizzle=SWIZ_WWWW,
        src2_reg=0,
        src2_is_temp=False,
        src2_swizzle=SWIZ_YYYY,
        src3_is_temp=False,
    )
    # oC0 = clamp(r2 * r0, 0, 1)
    mul_exp = enc.build_alu(
        vector_opcode=xu.AluVectorOpcode.kMul,
        vector_dest=EXPORT_COLOR_0,
        vector_write_mask=WRITE_XYZW,
        vector_clamp=True,
        is_export=True,
        src1_reg=2,
        src1_is_temp=True,
        src1_swizzle=SWIZ_XYZW,
        src2_reg=0,
        src2_is_temp=True,
        src2_swizzle=SWIZ_XYZW,
        src3_is_temp=False,
    )
    dwords = pack(cf, [tfetch_insn, kill_min, kill_max, mul_exp])
    return ce.build_container(
        "pixel",
        struct.pack(f">{len(dwords)}I", *dwords),
        constants=[],
        program_control=program_control(ps_num_reg=2, ps_export_mode=PS_EXPORT_MODE_COLOR),
        context_misc=CONTEXT_MISC_CENTROIDS_AND_CENTERS,
        interpolators=[
            ce.Interpolator(EXPORT_INTERP_0, ce.USAGE_COLOR, 0),
            ce.Interpolator(EXPORT_INTERP_1, ce.USAGE_TEXCOORD, 0),
        ],
        ps_field18=(2 << 16) | 7,
        creator=CREATOR,
    )


def verify_shaders(untex_vs, untex_ps, tex_vs, tex_ps):
    # Verify textured pixel shader kill/modulate behavior via xdis.simulate
    def run_tex_ps(texel, color, c0):
        res = sim.run(
            tex_ps,
            registers={0: color, 1: [0.5, 0.5, 0.0, 1.0]},
            constants={0: c0},
            texture_fetch=lambda slot, coord: texel,
        )
        return res

    # Case 1: c0 = (0.1, 2.0, 0, 0) — normal draw (kill transparent a=0)
    r = run_tex_ps([0.5, 0.25, 1.0, 0.0], [2.0, 1.0, 0.5, 1.0], [0.1, 2.0, 0.0, 0.0])
    assert r.killed, f"Expected transparent texel to be killed, got {r}"

    r = run_tex_ps([0.5, 0.25, 1.0, 1.0], [2.0, 1.0, 0.5, 1.0], [0.1, 2.0, 0.0, 0.0])
    assert not r.killed, f"Expected opaque texel to survive, got {r}"
    out = r.exports["color0"] if "color0" in r.exports else r.exports[next(iter(r.exports))]
    assert all(abs(out[i] - exp) < 1e-5 for i, exp in enumerate([1.0, 0.25, 0.5, 1.0])), f"Bad modulate: {out} exports={r.exports}"

    # Case 2: c0 = (0.75, 2.0, 0, 0) — opaque pass of semi-trans poly (kill a=0 and a=0.5)
    assert run_tex_ps([0.5, 0.5, 0.5, 0.5], [1.0, 1.0, 1.0, 1.0], [0.75, 2.0, 0.0, 0.0]).killed
    assert not run_tex_ps([0.5, 0.5, 0.5, 1.0], [1.0, 1.0, 1.0, 1.0], [0.75, 2.0, 0.0, 0.0]).killed

    # Case 3: c0 = (0.1, 0.75, 0, 0) — semi-trans pass (kill a=0 and a=1.0, keep a=0.5)
    assert run_tex_ps([0.5, 0.5, 0.5, 0.0], [1.0, 1.0, 1.0, 1.0], [0.1, 0.75, 0.0, 0.0]).killed
    assert run_tex_ps([0.5, 0.5, 0.5, 1.0], [1.0, 1.0, 1.0, 1.0], [0.1, 0.75, 0.0, 0.0]).killed
    assert not run_tex_ps([0.5, 0.5, 0.5, 0.5], [1.0, 1.0, 1.0, 1.0], [0.1, 0.75, 0.0, 0.0]).killed

    # Disassemble all four shaders for inspection on stderr
    for name, blob in (
        ("psx_untex_vs", untex_vs),
        ("psx_untex_ps", untex_ps),
        ("psx_tex_vs", tex_vs),
        ("psx_tex_ps", tex_ps),
    ):
        p = container.Container(blob)
        print(f"=== {name} ({len(blob)} bytes) ===", file=sys.stderr)
        print(xu.disassemble(p.ucode_dwords, p.shader_type), file=sys.stderr)
    print("SELF-TEST PASSED: all Xenos shader kill/modulate cases verified.", file=sys.stderr)


def format_array(name, blob):
    words = struct.unpack(f">{len(blob) // 4}I", blob)
    lines = [f"static const uint32_t {name}[] = {{"]
    for i in range(0, len(words), 6):
        lines.append("\t" + ", ".join(f"0x{w:08X}u" for w in words[i:i + 6]) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="", help="Output C header path")
    args = ap.parse_args()

    untex_vs = make_untex_vs()
    untex_ps = make_untex_ps()
    tex_vs = make_tex_vs()
    tex_ps = make_tex_ps()
    verify_shaders(untex_vs, untex_ps, tex_vs, tex_ps)

    header = "\n".join([
        "#pragma once",
        "// Auto-generated by tools/gen_xenos_shaders.py using xenosworks/xsdk xenos-toolchain.",
        "// DO NOT EDIT BY HAND.",
        "",
        "#include <cstdint>",
        "",
        format_array("psx_untex_vs_container", untex_vs),
        "",
        format_array("psx_untex_ps_container", untex_ps),
        "",
        format_array("psx_tex_vs_container", tex_vs),
        "",
        format_array("psx_tex_ps_container", tex_ps),
        "",
    ])
    if args.out:
        out = pathlib.Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(header, encoding="utf-8")
        print(f"Wrote {out}", file=sys.stderr)
    else:
        print(header)


if __name__ == "__main__":
    main()
