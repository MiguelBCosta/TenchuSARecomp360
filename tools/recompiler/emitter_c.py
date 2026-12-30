"""Portable C++17 (Big-Endian safe) code emitter for recompiled MIPS R3000A modules."""

import os
from .cfg import FunctionInfo, ModuleImage
from .decoder import Insn

# Functions that allow optional runtime enhancement hooks (implemented outside generated/).
HOOKED_FUNCS: dict[str, set[int]] = {
    # game file loader (native_loader.cpp) and XA play/stop/update (native_xa.cpp)
    # movie open / next frame / free frame (native_video.cpp)
    "slus": {0x80019838, 0x80016AE4, 0x80016C4C, 0x800168F8, 0x800177C4, 0x8001E0E4, 0x8001DFF4},
    "menu": {0x8002574C, 0x8001712C, 0x80017294, 0x80016F40, 0x80017DF0, 0x80029F98, 0x80029EA8},
    "ending": {0x8001C53C, 0x80016FE8, 0x80017150, 0x80016DFC, 0x80017D08, 0x80020DE8, 0x80020CF8},
    "main": {
        0x8005D6F4,  # game file loader
        0x8004EA84,  # XA play
        0x8004EBE8,  # XA stop
        0x8004E89C,  # XA per-frame update
        0x800399F4,  # stage load, ends at the briefing (native_briefing.cpp)
        0x80028484,  # Enemy vision & Ki meter distance (double-safe above 25000)
        0x800290C8,  # Actor-to-target angle + 2D distance (double-safe)
        0x80029198,  # Find nearest active actor within max range (double-safe)
        0x8002B4CC,  # Guard corpse discovery distance (double-safe above 25000)
        0x8002BD10,  # NPC/animal proximity AI (double-safe above 30000)
        0x8003AC1C,  # Sphere frustum cull (float precision + long far distance)
        0x8003AE24,  # Actor/enemy sleep manager (keep in-map enemies awake for extended draw distance)
        0x8003B3E4,  # World block loop (full 8x8x8 spatial grid, no 100-block cap)
        0x80064038,  # GsSetWorkBase (4 MB extended RAM packet buffer redirect)
    },
}

# The public functions of Sony's CD library, hooked so nothing reaches the drive (native_libcd.cpp).
LIBCD_FUNCS: dict[str, tuple[int, ...]] = {
    "slus": (0x8001A8F4, 0x8001AB48, 0x8001AB68, 0x8001ABB0, 0x8001ACEC, 0x8001AE20, 0x8001D814, 0x8001D914, 0x8001C8F4),
    "run": (0x80114DDC, 0x80116FF0, 0x80117010, 0x80117058, 0x80117194, 0x801172C8, 0x80116CBC, 0x80116DBC, 0x8011798C),
    "menu": (0x80026808, 0x80026A5C, 0x80026A7C, 0x80026AC4, 0x80026C00, 0x80026D34, 0x80029728, 0x80029828, 0x80028808),
    "ending": (0x8001D5F8, 0x8001D84C, 0x8001D86C, 0x8001D8B4, 0x8001D9F0, 0x8001DB24, 0x80020518, 0x80020618, 0x8001F5F8),
    "main": (0x8005E918, 0x8005EBBC, 0x8005EBDC, 0x8005EC24, 0x8005ED60, 0x8005EE94, 0x80061898, 0x80061998, 0x80060968),
}
for _module, _functions in LIBCD_FUNCS.items():
    HOOKED_FUNCS.setdefault(_module, set()).update(_functions)

# Sony's controller library (native_pad.cpp): StartCom, StopCom, GetState, InfoMode,
# SetActAlign, SetMainMode, SetAct, InitDirect.
LIBPAD_FUNCS: dict[str, tuple[int, ...]] = {
    "slus": (0x80040FF4, 0x80041014, 0x80041080, 0x80041140, 0x800413B4, 0x800413EC, 0x80041434, 0x80042FA4),
    "menu": (0x8004C1C8, 0x8004C1E8, 0x8004C254, 0x8004C314, 0x8004C588, 0x8004C5C0, 0x8004C608, 0x8004E178),
    "main": (0x80081BE8, 0x80081C08, 0x80081C74, 0x80081D34, 0x80081FA8, 0x80081FE0, 0x80082028, 0x80083CC8),
    "ending": (0x80043D08, 0x80043D28, 0x80043D94, 0x80043E54, 0x800440C8, 0x80044100, 0x80044148, 0x80045CB8),
}
for _module, _functions in LIBPAD_FUNCS.items():
    HOOKED_FUNCS.setdefault(_module, set()).update(_functions)


def _r_read(reg: int) -> str:
    if reg == 0:
        return "0u"
    return f"ctx.r[{reg}]"


def _r_write(reg: int, expr: str) -> str:
    if reg == 0:
        return f"(void)({expr});"
    return f"ctx.r[{reg}] = ({expr});"


def _simm_hex(val: int) -> str:
    if val < 0:
        return f"(-0x{-val:X} - 0)" if val == -0x80000000 else f"((int32_t){val})"
    return f"((int32_t){val})"


def _emit_simple(ins: Insn) -> str:
    mn = ins.mnemonic
    rs, rt, rd = ins.rs, ins.rt, ins.rd
    sh = ins.shamt
    uimm = f"0x{ins.uimm:04X}u"
    simm = f"((uint32_t)(int32_t)({ins.simm}))"

    if mn == "nop" or mn in ("cop0_nop", "cop2_nop", "cop_unused"):
        return ""
    if mn == "sll":
        if rt == 0 and rd == 0 and sh == 0:
            return ""
        return _r_write(rd, f"{_r_read(rt)} << {sh}")
    if mn == "srl":
        return _r_write(rd, f"{_r_read(rt)} >> {sh}")
    if mn == "sra":
        return _r_write(rd, f"(uint32_t)((int32_t){_r_read(rt)} >> {sh})")
    if mn == "sllv":
        return _r_write(rd, f"{_r_read(rt)} << ({_r_read(rs)} & 31u)")
    if mn == "srlv":
        return _r_write(rd, f"{_r_read(rt)} >> ({_r_read(rs)} & 31u)")
    if mn == "srav":
        return _r_write(rd, f"(uint32_t)((int32_t){_r_read(rt)} >> ({_r_read(rs)} & 31u))")
    if mn == "mfhi":
        return _r_write(rd, "ctx.hi")
    if mn == "mthi":
        return f"ctx.hi = {_r_read(rs)};"
    if mn == "mflo":
        return _r_write(rd, "ctx.lo")
    if mn == "mtlo":
        return f"ctx.lo = {_r_read(rs)};"
    if mn == "mult":
        return f"mips_mult(ctx, (int32_t){_r_read(rs)}, (int32_t){_r_read(rt)});"
    if mn == "multu":
        return f"mips_multu(ctx, {_r_read(rs)}, {_r_read(rt)});"
    if mn == "div":
        return f"mips_div(ctx, (int32_t){_r_read(rs)}, (int32_t){_r_read(rt)});"
    if mn == "divu":
        return f"mips_divu(ctx, {_r_read(rs)}, {_r_read(rt)});"
    if mn in ("add", "addu"):
        return _r_write(rd, f"{_r_read(rs)} + {_r_read(rt)}")
    if mn in ("sub", "subu"):
        return _r_write(rd, f"{_r_read(rs)} - {_r_read(rt)}")
    if mn == "and":
        return _r_write(rd, f"{_r_read(rs)} & {_r_read(rt)}")
    if mn == "or":
        return _r_write(rd, f"{_r_read(rs)} | {_r_read(rt)}")
    if mn == "xor":
        return _r_write(rd, f"{_r_read(rs)} ^ {_r_read(rt)}")
    if mn == "nor":
        return _r_write(rd, f"~({_r_read(rs)} | {_r_read(rt)})")
    if mn == "slt":
        return _r_write(rd, f"((int32_t){_r_read(rs)} < (int32_t){_r_read(rt)}) ? 1u : 0u")
    if mn == "sltu":
        return _r_write(rd, f"({_r_read(rs)} < {_r_read(rt)}) ? 1u : 0u")
    if mn in ("addi", "addiu"):
        if rs == 0:
            return _r_write(rt, f"0x{ins.simm & 0xFFFFFFFF:08X}u")
        return _r_write(rt, f"{_r_read(rs)} + {simm}")
    if mn == "slti":
        return _r_write(rt, f"((int32_t){_r_read(rs)} < (int32_t)({ins.simm})) ? 1u : 0u")
    if mn == "sltiu":
        return _r_write(rt, f"({_r_read(rs)} < {simm}) ? 1u : 0u")
    if mn == "andi":
        return _r_write(rt, f"{_r_read(rs)} & {uimm}")
    if mn == "ori":
        if rs == 0:
            return _r_write(rt, uimm)
        return _r_write(rt, f"{_r_read(rs)} | {uimm}")
    if mn == "xori":
        return _r_write(rt, f"{_r_read(rs)} ^ {uimm}")
    if mn == "lui":
        return _r_write(rt, f"0x{(ins.uimm << 16) & 0xFFFFFFFF:08X}u")
    if mn == "lb":
        return _r_write(rt, f"(uint32_t)(int32_t)(int8_t)psx_read8(ctx, {_r_read(rs)} + {simm})")
    if mn == "lbu":
        return _r_write(rt, f"(uint32_t)psx_read8(ctx, {_r_read(rs)} + {simm})")
    if mn == "lh":
        return _r_write(rt, f"(uint32_t)(int32_t)(int16_t)psx_read16(ctx, {_r_read(rs)} + {simm})")
    if mn == "lhu":
        return _r_write(rt, f"(uint32_t)psx_read16(ctx, {_r_read(rs)} + {simm})")
    if mn == "lw":
        return _r_write(rt, f"psx_read32(ctx, {_r_read(rs)} + {simm})")
    if mn == "lwl":
        return _r_write(rt, f"psx_lwl(ctx, {_r_read(rs)} + {simm}, {_r_read(rt)})")
    if mn == "lwr":
        return _r_write(rt, f"psx_lwr(ctx, {_r_read(rs)} + {simm}, {_r_read(rt)})")
    if mn == "sb":
        return f"psx_write8(ctx, {_r_read(rs)} + {simm}, (uint8_t){_r_read(rt)});"
    if mn == "sh":
        return f"psx_write16(ctx, {_r_read(rs)} + {simm}, (uint16_t){_r_read(rt)});"
    if mn == "sw":
        return f"psx_write32(ctx, {_r_read(rs)} + {simm}, {_r_read(rt)});"
    if mn == "swl":
        return f"psx_swl(ctx, {_r_read(rs)} + {simm}, {_r_read(rt)});"
    if mn == "swr":
        return f"psx_swr(ctx, {_r_read(rs)} + {simm}, {_r_read(rt)});"
    if mn == "lwc2":
        return f"gte_write_data(ctx, {rt}, psx_read32(ctx, {_r_read(rs)} + {simm}));"
    if mn == "swc2":
        return f"psx_write32(ctx, {_r_read(rs)} + {simm}, gte_read_data(ctx, {rt}));"
    if mn == "mfc0":
        return _r_write(rt, f"ctx.cop0[{rd}]")
    if mn == "mtc0":
        return f"psx_mtc0(ctx, {rd}, {_r_read(rt)});"
    if mn == "cfc0":
        return _r_write(rt, "0u")
    if mn == "ctc0":
        return ""
    if mn == "rfe":
        return "psx_rfe(ctx);"
    if mn == "mfc2":
        return _r_write(rt, f"gte_read_data(ctx, {rd})")
    if mn == "cfc2":
        return _r_write(rt, f"gte_read_ctrl(ctx, {rd})")
    if mn == "mtc2":
        return f"gte_write_data(ctx, {rd}, {_r_read(rt)});"
    if mn == "ctc2":
        return f"gte_write_ctrl(ctx, {rd}, {_r_read(rt)});"
    if mn == "gte_op":
        return f"gte_exec(ctx, 0x{ins.word:08X}u);"
    if mn == "syscall":
        return f"psx_syscall(ctx, 0x{ins.pc:08X}u);"
    if mn == "break":
        return f"psx_break(ctx, 0x{ins.pc:08X}u, 0x{(ins.word >> 6) & 0xFFFFF:X}u);"
    return f"psx_unknown(ctx, 0x{ins.pc:08X}u, 0x{ins.word:08X}u);"


def _branch_cond(ins: Insn) -> str:
    mn = ins.mnemonic
    rs, rt = ins.rs, ins.rt
    if mn == "beq":
        return f"({_r_read(rs)} == {_r_read(rt)})"
    if mn == "bne":
        return f"({_r_read(rs)} != {_r_read(rt)})"
    if mn == "blez":
        return f"((int32_t){_r_read(rs)} <= 0)"
    if mn == "bgtz":
        return f"((int32_t){_r_read(rs)} > 0)"
    if mn in ("bltz", "bltzal"):
        return f"((int32_t){_r_read(rs)} < 0)"
    if mn in ("bgez", "bgezal"):
        return f"((int32_t){_r_read(rs)} >= 0)"
    raise ValueError(f"Not a branch: {mn}")


def _emit_function(
    img: ModuleImage,
    fi: FunctionInfo,
    ns: str,
    all_entries: set[int],
) -> tuple[str, int]:
    """Emit C++ code for one function. Returns (code, unknown_opcode_count)."""
    unknown_count = 0
    lines: list[str] = []
    fn_name = f"fn_{fi.entry:08X}"
    lines.append(f"void {fn_name}(PsxContext& ctx) {{")
    lines.append("    const uint32_t _saved_ra = ctx.r[31];")
    lines.append("    (void)_saved_ra;")
    lines.append(f"    ctx.pc = 0x{fi.entry:08X}u;")
    lines.append("    if (ctx.tick_cycles(1u)) { /* irq handled */ }")
    if fi.entry in HOOKED_FUNCS.get(img.name, ()):
        lines.append(
            f"    if (tenchu_{img.name}_hook(ctx, 0x{fi.entry:08X}u)) "
            "{ const uint32_t _t = ctx.r[31]; if (_t == _saved_ra) return; ctx.dispatch(_t); return; }"
        )

    pcs = fi.ordered_pcs
    for idx, pc in enumerate(pcs):
        ins = fi.insns[pc]
        if ins.mnemonic == "unknown":
            unknown_count += 1
        if pc in fi.labels:
            lines.append(f"L_{pc:08X}:;")

        mn = ins.mnemonic
        if mn == "j":
            ds = fi.insns.get(pc + 4) or img.decode_at(pc + 4)
            ds_code = _emit_simple(ds)
            if ds_code:
                lines.append(f"    {ds_code}")
            tgt = ins.target
            if tgt <= pc:
                lines.append("    ctx.tick_cycles(2u); if (ctx.need_unwind()) return;")
            if tgt in fi.labels:
                lines.append(f"    goto L_{tgt:08X};")
            elif tgt in all_entries:
                lines.append(f"    {ns}::fn_{tgt:08X}(ctx); return;")
            else:
                lines.append(f"    ctx.dispatch(0x{tgt:08X}u); return;")
            continue

        if mn == "jal":
            ds = fi.insns.get(pc + 4) or img.decode_at(pc + 4)
            ds_code = _emit_simple(ds)
            lines.append(f"    ctx.r[31] = 0x{(pc + 8) & 0xFFFFFFFF:08X}u;")
            if ds_code:
                lines.append(f"    {ds_code}")
            tgt = ins.target
            if tgt in all_entries:
                lines.append(f"    {ns}::fn_{tgt:08X}(ctx);")
            else:
                lines.append(f"    ctx.dispatch(0x{tgt:08X}u);")
            lines.append("    if (ctx.need_unwind()) return;")
            continue

        if mn == "jr":
            ds = fi.insns.get(pc + 4) or img.decode_at(pc + 4)
            ds_code = _emit_simple(ds)
            lines.append(f"    {{ const uint32_t _t = {_r_read(ins.rs)};")
            if ds_code:
                lines.append(f"      {ds_code}")
            if ins.rs == 31:
                lines.append("      if (_t == _saved_ra) return;")
                lines.append("      ctx.dispatch(_t); return;")
            elif pc in fi.jump_tables:
                lines.append("      switch (_t) {")
                for tgt in fi.jump_tables[pc]:
                    if tgt in fi.labels:
                        lines.append(f"        case 0x{tgt:08X}u: goto L_{tgt:08X};")
                    elif tgt in all_entries:
                        lines.append(f"        case 0x{tgt:08X}u: {ns}::fn_{tgt:08X}(ctx); return;")
                    else:
                        lines.append(f"        case 0x{tgt:08X}u: ctx.dispatch(0x{tgt:08X}u); return;")
                lines.append("        default: ctx.dispatch(_t); return;")
                lines.append("      }")
            else:
                lines.append("      ctx.dispatch(_t); return;")
            lines.append("    }")
            continue

        if mn == "jalr":
            ds = fi.insns.get(pc + 4) or img.decode_at(pc + 4)
            ds_code = _emit_simple(ds)
            # Snapshot rs BEFORE overwriting rd (handles jalr $t0, $t0).
            lines.append(f"    {{ const uint32_t _t = {_r_read(ins.rs)};")
            if ins.rd != 0:
                lines.append(f"      ctx.r[{ins.rd}] = 0x{(pc + 8) & 0xFFFFFFFF:08X}u;")
            if ds_code:
                lines.append(f"      {ds_code}")
            lines.append("      ctx.dispatch(_t);")
            lines.append("    }")
            lines.append("    if (ctx.need_unwind()) return;")
            continue

        if ins.is_branch:
            ds = fi.insns.get(pc + 4) or img.decode_at(pc + 4)
            ds_code = _emit_simple(ds)
            cond = _branch_cond(ins)
            bt = ins.branch_target
            lines.append(f"    {{ const bool _c = {cond};")
            if mn in ("bltzal", "bgezal"):
                lines.append(f"      ctx.r[31] = 0x{(pc + 8) & 0xFFFFFFFF:08X}u;")
            if ds_code:
                lines.append(f"      {ds_code}")
            if mn in ("bltzal", "bgezal"):
                if bt in all_entries:
                    lines.append(f"      if (_c) {{ {ns}::fn_{bt:08X}(ctx); if (ctx.need_unwind()) return; }}")
                else:
                    lines.append(f"      if (_c) {{ ctx.dispatch(0x{bt:08X}u); if (ctx.need_unwind()) return; }}")
            else:
                if bt <= pc:
                    lines.append("      if (_c) { ctx.tick_cycles(4u); if (ctx.need_unwind()) return;")
                else:
                    lines.append("      if (_c) {")
                if bt in fi.labels:
                    lines.append(f"        goto L_{bt:08X};")
                elif bt in all_entries:
                    lines.append(f"        {ns}::fn_{bt:08X}(ctx); return;")
                else:
                    lines.append(f"        ctx.dispatch(0x{bt:08X}u); return;")
                lines.append("      }")
            lines.append("    }")
            continue

        # Check if this instruction is ONLY a delay slot of the immediately preceding control-flow
        # instruction AND is not itself a label target.
        prev_ins = fi.insns.get(pc - 4)
        if prev_ins is not None and prev_ins.is_control_flow and pc not in fi.labels:
            continue

        # Regular instruction
        code = _emit_simple(ins)
        if code:
            lines.append(f"    {code}")

        # If next pc is NOT in this function's insns and isn't a control-flow terminator,
        # emit a tail call or dispatch to fallthrough if it's in all_entries.
        nxt = pc + 4
        if nxt not in fi.insns and nxt in all_entries and nxt != fi.entry:
            lines.append(f"    {ns}::fn_{nxt:08X}(ctx); return;")

    lines.append("}")
    return "\n".join(lines), unknown_count


def emit_module(
    img: ModuleImage,
    functions: dict[int, FunctionInfo],
    out_dir: str,
    shard_size: int = 150,
) -> list[str]:
    """Emit header, sharded source files, and module dispatch table. Returns list of .cpp files."""
    os.makedirs(out_dir, exist_ok=True)
    ns = f"mod_{img.name}"
    sorted_entries = sorted(functions.keys())
    all_entries = set(sorted_entries)

    # Emit header
    hdr_path = os.path.join(out_dir, f"{ns}.h")
    with open(hdr_path, "w", encoding="utf-8", newline="\n") as hf:
        hf.write("#pragma once\n")
        hf.write('#include "cpu/psx_context.h"\n\n')
        hf.write(f"namespace {ns} {{\n")
        for entry in sorted_entries:
            hf.write(f"void fn_{entry:08X}(PsxContext& ctx);\n")
        hf.write("} // namespace " + ns + "\n\n")
        hf.write(f"extern const PsxModule g_{ns};\n")

    cpp_files: list[str] = []
    total_unknown = 0

    # Emit sharded function files
    for s_idx in range(0, len(sorted_entries), shard_size):
        chunk = sorted_entries[s_idx : s_idx + shard_size]
        shard_num = s_idx // shard_size
        shard_path = os.path.join(out_dir, f"{ns}_s{shard_num:02d}.cpp")
        with open(shard_path, "w", encoding="utf-8", newline="\n") as cf:
            cf.write(f'#include "{ns}.h"\n')
            cf.write('#include "cpu/psx_mem.h"\n')
            cf.write('#include "gte/psx_gte.h"\n')
            cf.write('#include "bios/psx_bios.h"\n')
            mod_hooks = HOOKED_FUNCS.get(img.name, ())
            if any(entry in mod_hooks for entry in chunk):
                cf.write('#include "mods/tenchu_enhancements.h"\n')
            cf.write("\n")
            cf.write("#if defined(__GNUC__)\n")
            cf.write('#pragma GCC diagnostic ignored "-Wunused-label"\n')
            cf.write('#pragma GCC diagnostic ignored "-Wunused-variable"\n')
            cf.write("#endif\n\n")
            cf.write(f"namespace {ns} {{\n\n")
            for entry in chunk:
                code, unk = _emit_function(img, functions[entry], ns, all_entries)
                total_unknown += unk
                cf.write(code)
                cf.write("\n\n")
            cf.write("} // namespace " + ns + "\n")
        cpp_files.append(shard_path)

    # Emit dispatch table
    table_path = os.path.join(out_dir, f"{ns}_table.cpp")
    with open(table_path, "w", encoding="utf-8", newline="\n") as tf:
        tf.write(f'#include "{ns}.h"\n\n')
        tf.write(f"static const PsxFuncEntry k_{ns}_entries[] = {{\n")
        for entry in sorted_entries:
            tf.write(f"    {{ 0x{entry:08X}u, &{ns}::fn_{entry:08X} }},\n")
        tf.write("};\n\n")
        tf.write(f"extern const PsxModule g_{ns} = {{\n")
        tf.write(f'    "{img.name}",\n')
        tf.write(f"    0x{img.pc0:08X}u,\n")
        tf.write(f"    0x{img.gp0:08X}u,\n")
        tf.write(f"    0x{img.text_addr:08X}u,\n")
        tf.write(f"    0x{img.text_size:08X}u,\n")
        tf.write(f"    0x{img.sp_base:08X}u,\n")
        tf.write(f"    0x{img.sp_off:08X}u,\n")
        tf.write(f"    k_{ns}_entries,\n")
        tf.write(f"    {len(sorted_entries)}u,\n")
        tf.write("};\n")
    cpp_files.append(table_path)

    jt_count = sum(len(f.jump_tables) for f in functions.values())
    print(
        f"[{ns}] functions={len(sorted_entries)} shards={len(cpp_files)-1} "
        f"jump_tables={jt_count} unknown_insns={total_unknown}"
    )
    return cpp_files
