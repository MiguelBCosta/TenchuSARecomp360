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


# --- Experimental lighting (TENCHU_MOD_PBR): a normal map lit by three lanterns and the moon.
# The light directions arrive per vertex already in the texture's tangent space, so the pixel
# shader needs vector operations only. Interpolators: r0 colour, r1 uv, r2-r4 lantern
# direction (w: attenuation), r5 moon direction, r6-r7 half vectors of the two nearest.
# Constants: c0 alpha limits, c1 ambient, c2 lantern colour, c3 moon colour, c5 (2, -1, 0, 0).
PBR_INTERPOLATORS = 8


def alu(op, dest, a, b, c=None, mask=WRITE_XYZW, clamp=False, export=False):
    """One vector instruction; a source is (register or constant, swizzle, is_temp)."""
    kwargs = dict(vector_opcode=op, vector_dest=dest, vector_write_mask=mask, vector_clamp=clamp, is_export=export,
                  src1_reg=a[0], src1_swizzle=a[1], src1_is_temp=a[2], src2_reg=b[0], src2_swizzle=b[1],
                  src2_is_temp=b[2], src3_is_temp=False)
    if c is not None:
        kwargs.update(src3_reg=c[0], src3_swizzle=c[1], src3_is_temp=c[2])
    return enc.build_alu(**kwargs)


def reg(n, swizzle=SWIZ_XYZW):
    return (n, swizzle, True)


def const(n, swizzle=SWIZ_XYZW):
    return (n, swizzle, False)


def program(groups, tail_alloc):
    """Control flow for instruction groups [(instructions, fetch sequence)], the last one after
    the allocation `tail_alloc`."""
    execs = []
    for insns, sequence in groups:
        for i in range(0, len(insns), 6):
            execs.append((insns[i:i + 6], (sequence >> (2 * i)) & 0xFFF))
    pairs = (len(execs) + 2) // 2
    cf, address, body = [], pairs, []
    for n, (insns, sequence) in enumerate(execs):
        last = n == len(execs) - 1
        if last:
            cf.append(enc.build_cf_alloc(alloc_type=tail_alloc))
        cf.append(execute(address, len(insns), end=last, sequence=sequence))
        address += len(insns)
        body.extend(insns)
    return pack(cf, body)


def make_pbr_ps():
    def fetch(slot, dest):
        return enc.build_tfetch(src=1, src_swizzle=TFETCH_SRC_XY, dest=dest, dest_swizzle=DEST_XYZW,
                                fetch_constant_index=slot, mag_filter=xu.TextureFilter.kUseFetchConst,
                                min_filter=xu.TextureFilter.kUseFetchConst,
                                mip_filter=xu.TextureFilter.kUseFetchConst, use_computed_lod=False,
                                sample_location=xu.SampleLocation.kCenter, dimension=xu.FetchOpDimension.k2D)

    op = xu.AluVectorOpcode
    ALBEDO, NORMAL, T, LIT, SPEC, T2, BASE, OUT = 8, 9, 10, 11, 12, 13, 14, 15
    code = [
        alu(op.kKillGt, 0, const(0, SWIZ_XXXX), reg(ALBEDO, SWIZ_WWWW), mask=0),
        alu(op.kKillGt, 0, reg(ALBEDO, SWIZ_WWWW), const(0, SWIZ_YYYY), mask=0),
        alu(op.kMad, NORMAL, reg(NORMAL), const(5, SWIZ_XXXX), const(5, SWIZ_YYYY), mask=0x7),
    ]
    for n, light in enumerate((2, 3, 4)):
        code.append(alu(op.kDp3, T, reg(NORMAL), reg(light), clamp=True))
        code.append(alu(op.kMul, T, reg(T), reg(light, SWIZ_WWWW)))
        code.append(alu(op.kMad, LIT, reg(T), const(2), const(1) if n == 0 else reg(LIT)))
    code.append(alu(op.kDp3, T, reg(NORMAL), reg(5), clamp=True))
    code.append(alu(op.kMad, LIT, reg(T), const(3), reg(LIT)))
    for dest, half, light in ((SPEC, 6, 2), (T2, 7, 3)):
        code.append(alu(op.kDp3, dest, reg(NORMAL), reg(half), clamp=True))
        code += [alu(op.kMul, dest, reg(dest), reg(dest))] * 4          # power 16
        code.append(alu(op.kMul, dest, reg(dest), reg(light, SWIZ_WWWW)))
    code += [
        alu(op.kAdd, SPEC, reg(SPEC), reg(T2)),
        alu(op.kMul, SPEC, reg(SPEC), reg(NORMAL, SWIZ_WWWW)),          # how shiny the texel is
        alu(op.kMul, SPEC, reg(SPEC), const(2)),
        alu(op.kMul, BASE, reg(ALBEDO), reg(0)),
        alu(op.kMad, OUT, reg(BASE), reg(LIT), reg(SPEC), mask=0x7),
        alu(op.kMax, OUT, reg(BASE), reg(BASE), mask=0x8),
        alu(op.kMax, EXPORT_COLOR_0, reg(OUT), reg(OUT), clamp=True, export=True),
    ]
    dwords = program([([fetch(0, ALBEDO), fetch(1, NORMAL)], 0b0101), (code, 0)], ALLOC_COLORS)
    return ce.build_container(
        "pixel", struct.pack(f">{len(dwords)}I", *dwords), constants=[],
        program_control=program_control(ps_num_reg=OUT, ps_export_mode=PS_EXPORT_MODE_COLOR),
        context_misc=CONTEXT_MISC_CENTROIDS_AND_CENTERS,
        interpolators=[ce.Interpolator(0, ce.USAGE_COLOR, 0)] +
                      [ce.Interpolator(i, ce.USAGE_TEXCOORD, i - 1) for i in range(1, PBR_INTERPOLATORS)],
        ps_field18=(PBR_INTERPOLATORS << 16) | 7, creator=CREATOR)


def make_pbr_vs():
    # position, colour, uv, three lantern directions, moon direction, two half vectors
    attributes = [(FORMAT_32_32_32_32_FLOAT, DEST_XYZW, USAGE_POSITION, 0),
                  (FORMAT_32_32_32_32_FLOAT, DEST_XYZW, USAGE_COLOR, 0),
                  (FORMAT_32_32_FLOAT, DEST_XY01, USAGE_TEXCOORD, 0)]
    attributes += [(FORMAT_32_32_32_32_FLOAT, DEST_XYZW, USAGE_TEXCOORD, i) for i in range(1, 7)]
    fetches = [vfetch(1 + i, fmt, swizzle) for i, (fmt, swizzle, _, _) in enumerate(attributes)]
    exports = [export_vec(EXPORT_INTERP_0 + i, 2 + i) for i in range(PBR_INTERPOLATORS)]
    # CF: three fetch execs, position, interpolators (two execs)
    cf = [execute(4, 4, sequence=0b01010101, vc_hi=0b1111),
          execute(8, 4, sequence=0b01010101, vc_hi=0b1111), execute(12, 1, sequence=0b01, vc_hi=0b1),
          enc.build_cf_alloc(alloc_type=ALLOC_POSITION), execute(13, 1),
          enc.build_cf_alloc(alloc_type=ALLOC_INTERPOLATORS), execute(14, 6), execute(20, 2, end=True)]
    dwords = pack(cf, fetches + [export_vec(EXPORT_POSITION, 1)] + exports)
    return ce.build_container(
        "vertex", struct.pack(f">{len(dwords)}I", *dwords), constants=[],
        program_control=program_control(vs_num_reg=len(attributes), vs_resource=1,
                                        vs_export_count=PBR_INTERPOLATORS - 1),
        context_misc=0,
        interpolators=[ce.Interpolator(0, ce.USAGE_COLOR, 0)] +
                      [ce.Interpolator(i, ce.USAGE_TEXCOORD, i - 1) for i in range(1, PBR_INTERPOLATORS)],
        vertex_elements=[ce.VertexElement(4 + i, usage, index)
                         for i, (_, _, usage, index) in enumerate(attributes)],
        creator=CREATOR)


def verify_pbr(vs, ps):
    def run(albedo, normal, lights, ambient, torch, moon, alpha=(0.1, 2.0)):
        registers = {0: [1.0, 0.5, 1.0, 1.0], 1: [0.5, 0.5, 0.0, 1.0]}
        for i, value in enumerate(lights):
            registers[2 + i] = value
        return sim.run(ps, registers=registers,
                       constants={0: [alpha[0], alpha[1], 0, 0], 1: ambient, 2: torch, 3: moon, 5: [2.0, -1.0, 0, 0]},
                       texture_fetch=lambda slot, coord: albedo if slot == 0 else normal)

    off = [0.0, 0.0, -1.0, 0.0]
    flat = [0.5, 0.5, 1.0, 0.0]                       # normal (0, 0, 1), not shiny
    up = [0.0, 0.0, 1.0, 1.0]
    albedo = [0.8, 0.6, 0.4, 1.0]

    def colour(r):
        return r.exports.get("color0", r.exports[next(iter(r.exports))])

    def close(a, b):
        assert all(abs(x - y) < 1e-4 for x, y in zip(a, b)), (a, b)

    none = [off] * 6
    close(colour(run(albedo, flat, none, [0.5] * 4, [1, 0, 0, 0], [0, 0, 1, 0])), [0.4, 0.15, 0.2, 1.0])
    one = [up] + [off] * 5                            # one lantern straight above the surface
    close(colour(run(albedo, flat, one, [0.5] * 4, [0.5, 0, 0, 0], [0, 0, 0, 0])), [0.8, 0.15, 0.2, 1.0])
    two = [up, up, off, off, off, off]                # two add up
    close(colour(run(albedo, flat, two, [0.2] * 4, [0.2, 0.2, 0.2, 0], [0, 0, 0, 0])), [0.48, 0.18, 0.24, 1.0])
    moon = [off, off, off, [0.0, 0.0, 1.0, 0.0], off, off]
    close(colour(run(albedo, flat, moon, [0.5] * 4, [0, 0, 0, 0], [0, 0, 0.5, 0])), [0.4, 0.15, 0.4, 1.0])
    shiny = [0.5, 0.5, 1.0, 1.0]                      # the highlight adds to the colour
    spec = [up, off, off, off, [0.0, 0.0, 1.0, 0.0], off]
    close(colour(run(albedo, shiny, spec, [0.0] * 4, [0.1, 0.1, 0.1, 0], [0, 0, 0, 0])), [0.18, 0.13, 0.14, 1.0])
    assert run([0.8, 0.6, 0.4, 0.0], flat, none, [1] * 4, [0] * 4, [0] * 4).killed
    for name, blob in (("psx_pbr_vs", vs), ("psx_pbr_ps", ps)):
        parsed = container.Container(blob)
        print(f"=== {name} ({len(blob)} bytes) ===", file=sys.stderr)
        print(xu.disassemble(parsed.ucode_dwords, parsed.shader_type), file=sys.stderr)
    print("SELF-TEST PASSED: lighting shader.", file=sys.stderr)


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
    pbr_vs, pbr_ps = make_pbr_vs(), make_pbr_ps()
    verify_pbr(pbr_vs, pbr_ps)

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
        format_array("psx_pbr_vs_container", pbr_vs),
        "",
        format_array("psx_pbr_ps_container", pbr_ps),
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
