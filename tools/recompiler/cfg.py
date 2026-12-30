"""Static function discovery, CFG builder, and jump table recovery for PS-X EXEs."""

from collections import deque
from dataclasses import dataclass, field
import struct

from .decoder import Insn, decode


@dataclass
class FunctionInfo:
    entry: int
    insns: dict[int, Insn] = field(default_factory=dict)
    labels: set[int] = field(default_factory=set)
    jump_tables: dict[int, list[int]] = field(default_factory=dict)  # jr_pc -> [targets]
    callees: set[int] = field(default_factory=set)
    tail_calls: set[int] = field(default_factory=set)
    ordered_pcs: list[int] = field(default_factory=list)


@dataclass
class ModuleImage:
    name: str
    pc0: int
    gp0: int
    text_addr: int
    text_size: int
    sp_base: int
    sp_off: int
    raw_exe: bytes
    code: bytes
    words: tuple[int, ...]

    def in_bounds(self, addr: int) -> bool:
        return (
            (addr & 3) == 0
            and self.text_addr <= addr < self.text_addr + self.text_size
        )

    def read_u32(self, addr: int) -> int | None:
        if not self.in_bounds(addr):
            return None
        off = (addr - self.text_addr) >> 2
        return self.words[off]

    def decode_at(self, addr: int) -> Insn:
        off = (addr - self.text_addr) >> 2
        return decode(addr, self.words[off])


def load_psx_exe(path: str, name: str) -> ModuleImage:
    with open(path, "rb") as f:
        raw = f.read()
    if raw[:8] != b"PS-X EXE":
        raise ValueError(f"{path} is not a PS-X EXE")
    pc0, gp0, t_addr, t_size, _, _, _, _, sp_base, sp_off = struct.unpack_from(
        "<10I", raw, 16
    )
    code = raw[2048 : 2048 + t_size]
    if len(code) < t_size:
        code = code + b"\x00" * (t_size - len(code))
    n_words = t_size >> 2
    words = struct.unpack(f"<{n_words}I", code[: n_words * 4])
    return ModuleImage(
        name=name,
        pc0=pc0,
        gp0=gp0,
        text_addr=t_addr,
        text_size=t_size,
        sp_base=sp_base,
        sp_off=sp_off,
        raw_exe=raw,
        code=code,
        words=words,
    )


def _is_bios_stub(img: ModuleImage, addr: int) -> bool:
    if not img.in_bounds(addr) or not img.in_bounds(addr + 8):
        return False
    w0 = img.read_u32(addr)
    w1 = img.read_u32(addr + 4)
    w2 = img.read_u32(addr + 8)
    return (
        w0 in (0x240A00A0, 0x240A00B0, 0x240A00C0, 0x340A00A0, 0x340A00B0, 0x340A00C0)
        and w1 == 0x01400008
        and (w2 >> 16) in (0x2409, 0x3409)
    )


def _looks_like_valid_func_start(img: ModuleImage, addr: int, code_end: int) -> bool:
    if not img.in_bounds(addr) or addr >= code_end:
        return False
    if _is_bios_stub(img, addr):
        return True
    w0 = img.read_u32(addr)
    if w0 is None or w0 == 0:
        return False
    # Common prologues:
    # addiu $sp, $sp, -N
    if (w0 & 0xFFFF8000) == 0x27BD8000:
        return True
    # lui $reg, imm
    insn0 = decode(addr, w0)
    if insn0.mnemonic == "unknown":
        return False
    # Check up to 12 instructions for any unknown opcodes
    bad = 0
    for i in range(min(12, (code_end - addr) >> 2)):
        w = img.read_u32(addr + i * 4)
        if w is None:
            break
        ins = decode(addr + i * 4, w)
        if ins.mnemonic == "unknown":
            bad += 1
            break
        if ins.mnemonic == "jr" and ins.rs == 31:
            return True
    if bad:
        return False
    # Require a plausible first opcode
    return insn0.mnemonic in (
        "addiu", "addi", "lui", "lw", "lh", "lhu", "lb", "lbu",
        "sw", "sh", "sb", "or", "addu", "subu", "and", "andi", "ori",
        "sll", "srl", "sra", "slt", "slti", "sltiu", "sltu",
        "beq", "bne", "blez", "bgtz", "bltz", "bgez", "j", "jal",
        "mfc0", "mtc0", "mfc2", "cfc2", "mtc2", "ctc2", "lwc2", "swc2",
        "jr", "syscall", "mfhi", "mflo",
    )


def _find_jump_table_targets(
    img: ModuleImage,
    func_entry: int,
    jr_insn: Insn,
    func_insns: dict[int, Insn],
    code_end: int,
) -> list[int]:
    """Heuristically recover switch jump table targets for `jr $reg`."""
    reg = jr_insn.rs
    if reg == 31:
        return []

    # Collect up to 20 preceding instructions inside this function by walking pc-4
    history: list[Insn] = []
    cur = jr_insn.pc - 4
    for _ in range(20):
        if cur < func_entry or cur not in func_insns:
            break
        history.append(func_insns[cur])
        cur -= 4

    # Full reverse list of all instructions discovered in this function before jr_insn.pc
    # (catches loop-hoisted jump-table base registers like `lui/addiu $s5, ...`!)
    all_before: list[Insn] = [
        func_insns[p] for p in sorted(func_insns.keys(), reverse=True) if p < jr_insn.pc
    ]

    # Track the instruction that loaded `reg` via lw
    load_insn = None
    for ins in history:
        if ins.mnemonic == "lw" and ins.rt == reg:
            load_insn = ins
            break
    if load_insn is None:
        return []

    # Now trace the base register `base = load_insn.rs` back to a `lui` (+ optional addiu/ori)
    base_reg = load_insn.rs
    table_lo = load_insn.simm
    table_hi = None
    idx_reg = None
    bound = None

    for ins in history:
        if ins.pc >= load_insn.pc:
            continue
        if table_hi is None:
            if ins.mnemonic == "lui" and ins.rt == base_reg:
                table_hi = ins.uimm << 16
                break
            elif ins.mnemonic in ("addu", "add") and ins.rd == base_reg:
                # addu $base, $idx_shifted, $ptr_reg  OR  addu $base, $ptr_reg, $idx_shifted
                # Follow either operand back through addiu/ori to find lui + lo offset!
                # Check all_before so loop-hoisted registers (e.g. $s5) are recovered too.
                r_a, r_b = ins.rs, ins.rt
                found = False
                min_hi = (img.text_addr >> 16)
                max_hi = ((img.text_addr + img.text_size) >> 16) + 1
                for cand_reg in (r_a, r_b):
                    cur_reg = cand_reg
                    cand_lo = load_insn.simm
                    cand_hi = None
                    for prev in all_before:
                        if prev.pc >= ins.pc:
                            continue
                        if prev.mnemonic == "lui" and prev.rt == cur_reg:
                            if min_hi <= prev.uimm <= max_hi:
                                cand_hi = prev.uimm << 16
                            break
                        elif prev.mnemonic == "addiu" and prev.rt == cur_reg:
                            cand_lo += prev.simm
                            cur_reg = prev.rs
                        elif prev.mnemonic == "ori" and prev.rt == cur_reg:
                            cand_lo |= prev.uimm
                            cur_reg = prev.rs
                        elif (
                            (prev.mnemonic in ("add", "addu", "sub", "subu", "and", "or", "xor", "nor", "sll", "srl", "sra", "sllv", "srlv", "srav", "slt", "sltu") and prev.rd == cur_reg)
                            or (prev.mnemonic in ("lw", "lh", "lhu", "lb", "lbu", "andi", "xori", "slti", "sltiu", "addi") and prev.rt == cur_reg)
                        ):
                            # Register was overwritten by something other than table address construction
                            break
                    if cand_hi is not None:
                        cand_addr = (cand_hi + cand_lo) & 0xFFFFFFFF
                        if img.in_bounds(cand_addr):
                            table_hi = cand_hi
                            table_lo = cand_lo
                            found = True
                            break
                if found:
                    break
            elif ins.mnemonic == "addiu" and ins.rt == base_reg:
                table_lo += ins.simm
                base_reg = ins.rs
            elif ins.mnemonic == "ori" and ins.rt == base_reg:
                table_lo |= ins.uimm
                base_reg = ins.rs

    # Search for sltiu bound anywhere earlier in the local window or up to 28 insns back
    cur = jr_insn.pc - 4
    for _ in range(28):
        if cur < func_entry or cur not in func_insns:
            break
        ins = func_insns[cur]
        if ins.mnemonic == "sltiu" and 1 <= ins.uimm <= 256:
            # Prefer a reasonable case count near the switch
            if bound is None:
                bound = ins.uimm
                idx_reg = ins.rs
        cur -= 4

    if table_hi is None:
        return []
    table_addr = (table_hi + table_lo) & 0xFFFFFFFF
    if not img.in_bounds(table_addr):
        return []

    # Check if table entries are valid code addresses close to jr_insn.pc
    max_entries = bound if bound is not None else 128
    # Note: sltiu N tests index < N, so there are N entries (sometimes N+1 if > branch used, handled carefully)
    targets: list[int] = []
    max_dist = 0x10000
    for i in range(max_entries):
        entry_addr = table_addr + i * 4
        val = img.read_u32(entry_addr)
        if val is None or not img.in_bounds(val) or val >= code_end:
            break
        if val < func_entry or val > jr_insn.pc + max_dist:
            # Allow backward targets within same function or forward targets within code
            if abs(val - jr_insn.pc) > max_dist:
                break
        targets.append(val)

    # Validate minimum plausibility
    if len(targets) < 2:
        return []
    # Check that first target doesn't point to an unknown opcode
    if any(img.decode_at(t).mnemonic == "unknown" for t in targets[:4]):
        return []
    return sorted(set(targets))


def discover_module(img: ModuleImage) -> dict[int, FunctionInfo]:
    """Discover all functions and their CFGs in a PS-X EXE."""
    # First pass: estimate end of .text section by scanning for known functions from PC0
    # and all jal targets / function prologues.
    known_entries: set[int] = {img.pc0}
    processed_entries: set[int] = set()
    functions: dict[int, FunctionInfo] = {}

    # Seed from all direct `jal` targets in the whole image that look valid,
    # and all BIOS stub starts.
    for i, w in enumerate(img.words):
        addr = img.text_addr + i * 4
        if _is_bios_stub(img, addr):
            known_entries.add(addr)

    # Seed from reachable code first to locate the real .text boundary.
    def explore_reach(seed_entries: set[int], code_end: int) -> tuple[set[int], set[int]]:
        visited: set[int] = set()
        new_entries: set[int] = set()
        q = deque(sorted(seed_entries))
        while q:
            entry = q.popleft()
            if entry in visited or not img.in_bounds(entry) or entry >= code_end:
                continue
            fq = deque([entry])
            f_insns: dict[int, Insn] = {}
            while fq:
                pc = fq.popleft()
                if pc in f_insns or not img.in_bounds(pc) or pc >= code_end:
                    continue
                ins = img.decode_at(pc)
                f_insns[pc] = ins
                visited.add(pc)
                mn = ins.mnemonic
                if mn == "unknown":
                    continue
                if mn == "jal":
                    if img.in_bounds(ins.target) and ins.target < code_end:
                        new_entries.add(ins.target)
                        if ins.target not in visited:
                            q.append(ins.target)
                    # Delay slot + fallthrough
                    if img.in_bounds(pc + 4):
                        f_insns.setdefault(pc + 4, img.decode_at(pc + 4))
                        visited.add(pc + 4)
                    fq.append(pc + 8)
                elif mn == "jalr":
                    if img.in_bounds(pc + 4):
                        f_insns.setdefault(pc + 4, img.decode_at(pc + 4))
                        visited.add(pc + 4)
                    fq.append(pc + 8)
                elif mn == "j":
                    if img.in_bounds(pc + 4):
                        f_insns.setdefault(pc + 4, img.decode_at(pc + 4))
                        visited.add(pc + 4)
                    if img.in_bounds(ins.target) and ins.target < code_end:
                        # Follow intra-function jumps conservatively; later we split cleanly
                        if abs(ins.target - entry) < 0x4000:
                            fq.append(ins.target)
                        else:
                            new_entries.add(ins.target)
                            if ins.target not in visited:
                                q.append(ins.target)
                elif mn == "jr":
                    if img.in_bounds(pc + 4):
                        f_insns.setdefault(pc + 4, img.decode_at(pc + 4))
                        visited.add(pc + 4)
                    if ins.rs != 31:
                        jt = _find_jump_table_targets(img, entry, ins, f_insns, code_end)
                        for t in jt:
                            fq.append(t)
                elif ins.is_branch:
                    if img.in_bounds(pc + 4):
                        f_insns.setdefault(pc + 4, img.decode_at(pc + 4))
                        visited.add(pc + 4)
                    bt = ins.branch_target
                    if img.in_bounds(bt) and bt < code_end:
                        if mn in ("bltzal", "bgezal"):
                            new_entries.add(bt)
                            if bt not in visited:
                                q.append(bt)
                        else:
                            fq.append(bt)
                    fq.append(pc + 8)
                else:
                    fq.append(pc + 4)
        return visited, new_entries

    full_end = img.text_addr + img.text_size
    visited, found = explore_reach(known_entries, full_end)
    known_entries.update(found)

    # Also seed `addiu $sp, $sp, -N` prologues inside the range spanned by reachable code
    # plus a generous margin (handles unreferenced helper functions in .text).
    max_code_pc = max(visited) if visited else img.pc0
    # Scan forward from max_code_pc looking for more prologues / jr $ra patterns
    code_end = min(full_end, max_code_pc + 0x10000)

    # Iteratively discover function entries from:
    # 1. `jal` targets
    # 2. `lui`+`addiu`/`ori` code pointers referenced in code (callbacks passed to PsyQ!)
    # 3. `jr $ra` + delay slot + optional nop padding followed by a valid function start
    # 4. Aligned pointers in the entire EXE matching a valid function start inside code_end
    for _pass in range(6):
        prev_count = len(known_entries)

        # (a) Scan for function starts immediately after `jr $ra` + delay slot (+ nop padding)
        # inside discovered region. Catches GCC-scheduled prologues that put lui/lw before addiu $sp.
        for i in range(len(img.words)):
            addr = img.text_addr + i * 4
            if addr >= code_end or addr in known_entries:
                continue
            w = img.words[i]
            if (w & 0xFFFF8000) == 0x27BD8000:  # addiu $sp, $sp, -N
                j = i - 1
                while j >= 0 and img.words[j] == 0:
                    j -= 1
                is_after_ret = (
                    (j >= 0 and img.words[j] == 0x03E00008)
                    or (j >= 1 and (img.words[j - 1] == 0x03E00008 or (img.words[j - 1] >> 26) == 2))
                )
                if is_after_ret:
                    known_entries.add(addr)
            elif w != 0 and addr <= max_code_pc:
                j = i - 1
                while j >= 0 and img.words[j] == 0:
                    j -= 1
                is_after_ret = (
                    (j >= 0 and img.words[j] == 0x03E00008)
                    or (j >= 1 and img.words[j - 1] == 0x03E00008)
                )
                if is_after_ret and _looks_like_valid_func_start(img, addr, code_end):
                    known_entries.add(addr)

        # (b) Scan discovered instructions for lui + addiu/ori pairs forming pointers into code
        for pc in list(visited):
            if not img.in_bounds(pc):
                continue
            ins = img.decode_at(pc)
            if ins.mnemonic == "lui" and ins.uimm in range(
                (img.text_addr >> 16), ((code_end - 1) >> 16) + 2
            ):
                hi = ins.uimm << 16
                # Look ahead up to 6 instructions for addiu/ori using this reg
                for k in range(1, 7):
                    naddr = pc + k * 4
                    if not img.in_bounds(naddr):
                        break
                    nins = img.decode_at(naddr)
                    if nins.mnemonic == "addiu" and nins.rs == ins.rt:
                        cand = (hi + nins.simm) & 0xFFFFFFFF
                        if (
                            cand not in known_entries
                            and img.in_bounds(cand)
                            and cand < code_end
                            and _looks_like_valid_func_start(img, cand, code_end)
                            and _is_after_func_end_or_stub(img, cand)
                        ):
                            known_entries.add(cand)
                    elif nins.mnemonic == "ori" and nins.rs == ins.rt:
                        cand = (hi | nins.uimm) & 0xFFFFFFFF
                        if (
                            cand not in known_entries
                            and img.in_bounds(cand)
                            and cand < code_end
                            and _looks_like_valid_func_start(img, cand, code_end)
                            and _is_after_func_end_or_stub(img, cand)
                        ):
                            known_entries.add(cand)

        # (c) Scan data tables (after max_code_pc) for function pointers pointing to function starts
        # Also include pointers inside the whole EXE that land on a prologue or BIOS stub
        for i, w in enumerate(img.words):
            if (
                (w & 3) == 0
                and img.text_addr <= w < code_end
                and w not in known_entries
                and _is_after_func_end_or_stub(img, w)
                and _looks_like_valid_func_start(img, w, code_end)
            ):
                # Extra filter: require either prologue (`addiu $sp, -N`), BIOS stub, or
                # word right after `jr $ra`+delay+nop inside [text_addr, max_code_pc].
                if w <= max_code_pc + 4 or _is_bios_stub(img, w):
                    known_entries.add(w)

        new_vis, new_ent = explore_reach(known_entries - processed_entries, code_end)
        visited.update(new_vis)
        known_entries.update(new_ent)
        if visited:
            max_code_pc = max(max_code_pc, max(visited))
            code_end = min(full_end, max_code_pc + 0x10000)

        if len(known_entries) == prev_count:
            break

    # Final pass: also include any jump target that crosses into another entry as a known entry.
    sorted_entries = sorted(e for e in known_entries if img.in_bounds(e) and e < code_end)
    entry_set = set(sorted_entries)

    # Build exact per-function CFG, ensuring functions don't eat into neighboring entry points
    # except via explicit tail-calls (`j other_entry` or fallthrough).
    entry_idx_map = {e: i for i, e in enumerate(sorted_entries)}

    def next_entry_after(addr: int) -> int:
        # Simple binary search
        lo, hi = 0, len(sorted_entries)
        while lo < hi:
            mid = (lo + hi) // 2
            if sorted_entries[mid] <= addr:
                lo = mid + 1
            else:
                hi = mid
        return sorted_entries[lo] if lo < len(sorted_entries) else code_end

    # Build functions with jump table resolution
    for entry in sorted_entries:
        fi = FunctionInfo(entry=entry)
        hard_limit = next_entry_after(entry)
        fq = deque([entry])
        in_queue: set[int] = {entry}
        while fq:
            pc = fq.popleft()
            if pc in fi.insns or not img.in_bounds(pc) or pc >= code_end:
                continue
            if pc != entry and pc in entry_set:
                fi.tail_calls.add(pc)
                continue
            # Do not walk past another function's entry unless reached by explicit branch
            # (branches into another entry are handled above by `pc in entry_set`).
            ins = img.decode_at(pc)
            fi.insns[pc] = ins
            mn = ins.mnemonic

            if mn == "unknown":
                continue

            if mn == "jal":
                fi.callees.add(ins.target)
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if pc + 8 < hard_limit or (pc + 8 not in entry_set):
                    if pc + 8 not in in_queue and pc + 8 < code_end:
                        if pc + 8 not in entry_set:
                            fq.append(pc + 8)
                            in_queue.add(pc + 8)
                        else:
                            fi.tail_calls.add(pc + 8)
            elif mn == "jalr":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if pc + 8 not in in_queue and pc + 8 < code_end:
                    if pc + 8 not in entry_set:
                        fq.append(pc + 8)
                        in_queue.add(pc + 8)
                    else:
                        fi.tail_calls.add(pc + 8)
            elif mn == "j":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                tgt = ins.target
                if img.in_bounds(tgt) and tgt < code_end:
                    if tgt in entry_set:
                        fi.tail_calls.add(tgt)
                    elif entry <= tgt < hard_limit:
                        fi.labels.add(tgt)
                        if tgt not in in_queue:
                            fq.append(tgt)
                            in_queue.add(tgt)
                    else:
                        # Tail call to an external/shared label
                        fi.tail_calls.add(tgt)
            elif mn == "jr":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if ins.rs != 31:
                    jt = _find_jump_table_targets(img, entry, ins, fi.insns, code_end)
                    if jt:
                        fi.jump_tables[pc] = jt
                        for tgt in jt:
                            if tgt in entry_set and tgt != entry:
                                fi.tail_calls.add(tgt)
                            else:
                                fi.labels.add(tgt)
                                if tgt not in in_queue:
                                    fq.append(tgt)
                                    in_queue.add(tgt)
            elif ins.is_branch:
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                bt = ins.branch_target
                if mn in ("bltzal", "bgezal"):
                    if img.in_bounds(bt) and bt < code_end:
                        fi.callees.add(bt)
                else:
                    if img.in_bounds(bt) and bt < code_end:
                        if bt in entry_set and bt != entry:
                            fi.tail_calls.add(bt)
                        elif entry <= bt < hard_limit:
                            fi.labels.add(bt)
                            if bt not in in_queue:
                                fq.append(bt)
                                in_queue.add(bt)
                        else:
                            # Cross-boundary branch; treat as dispatch/tailcall
                            fi.tail_calls.add(bt)
                if pc + 8 not in in_queue and pc + 8 < code_end:
                    if pc + 8 not in entry_set:
                        fq.append(pc + 8)
                        in_queue.add(pc + 8)
                    else:
                        fi.tail_calls.add(pc + 8)
            else:
                if pc + 4 not in in_queue and pc + 4 < code_end:
                    if pc + 4 not in entry_set:
                        fq.append(pc + 4)
                        in_queue.add(pc + 4)
                    else:
                        fi.tail_calls.add(pc + 4)

        fi.ordered_pcs = sorted(fi.insns.keys())
        functions[entry] = fi

    # Ensure every callee and tail_call inside code_end has a function entry!
    extra_entries: set[int] = set()
    for fi in functions.values():
        for tgt in fi.callees | fi.tail_calls:
            if tgt not in functions and img.in_bounds(tgt) and tgt < code_end:
                extra_entries.add(tgt)

    while extra_entries:
        entry = extra_entries.pop()
        if entry in functions:
            continue
        fi = FunctionInfo(entry=entry)
        fq = deque([entry])
        in_queue = {entry}
        while fq:
            pc = fq.popleft()
            if pc in fi.insns or not img.in_bounds(pc) or pc >= code_end:
                continue
            if pc != entry and pc in functions:
                fi.tail_calls.add(pc)
                continue
            ins = img.decode_at(pc)
            fi.insns[pc] = ins
            mn = ins.mnemonic
            if mn == "unknown":
                continue
            if mn == "jal":
                fi.callees.add(ins.target)
                if img.in_bounds(ins.target) and ins.target < code_end and ins.target not in functions:
                    extra_entries.add(ins.target)
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if pc + 8 < code_end and pc + 8 not in in_queue:
                    fq.append(pc + 8)
                    in_queue.add(pc + 8)
            elif mn == "jalr":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if pc + 8 < code_end and pc + 8 not in in_queue:
                    fq.append(pc + 8)
                    in_queue.add(pc + 8)
            elif mn == "j":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                tgt = ins.target
                if img.in_bounds(tgt) and tgt < code_end:
                    if tgt in functions:
                        fi.tail_calls.add(tgt)
                    else:
                        fi.labels.add(tgt)
                        if tgt not in in_queue:
                            fq.append(tgt)
                            in_queue.add(tgt)
            elif mn == "jr":
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                if ins.rs != 31:
                    jt = _find_jump_table_targets(img, entry, ins, fi.insns, code_end)
                    if jt:
                        fi.jump_tables[pc] = jt
                        for tgt in jt:
                            if tgt in functions and tgt != entry:
                                fi.tail_calls.add(tgt)
                            else:
                                fi.labels.add(tgt)
                                if tgt not in in_queue:
                                    fq.append(tgt)
                                    in_queue.add(tgt)
            elif ins.is_branch:
                if img.in_bounds(pc + 4):
                    fi.insns.setdefault(pc + 4, img.decode_at(pc + 4))
                bt = ins.branch_target
                if mn in ("bltzal", "bgezal"):
                    if img.in_bounds(bt) and bt < code_end:
                        fi.callees.add(bt)
                        if bt not in functions:
                            extra_entries.add(bt)
                else:
                    if img.in_bounds(bt) and bt < code_end:
                        if bt in functions and bt != entry:
                            fi.tail_calls.add(bt)
                        else:
                            fi.labels.add(bt)
                            if bt not in in_queue:
                                fq.append(bt)
                                in_queue.add(bt)
                if pc + 8 < code_end and pc + 8 not in in_queue:
                    fq.append(pc + 8)
                    in_queue.add(pc + 8)
            else:
                if pc + 4 < code_end and pc + 4 not in in_queue:
                    fq.append(pc + 4)
                    in_queue.add(pc + 4)
        fi.ordered_pcs = sorted(fi.insns.keys())
        functions[entry] = fi

    return functions


def _is_after_func_end_or_stub(img: ModuleImage, addr: int) -> bool:
    if _is_bios_stub(img, addr):
        return True
    if addr <= img.text_addr + 8:
        return True
    w_prev = img.read_u32(addr - 4)
    if w_prev is None:
        return False
    # Right after nop padding following jr $ra + delay slot
    cur = addr - 4
    nops = 0
    while cur >= img.text_addr and img.read_u32(cur) == 0 and nops < 8:
        cur -= 4
        nops += 1
    if cur - 4 >= img.text_addr:
        w_branch = img.read_u32(cur - 4)
        if w_branch == 0x03E00008:  # jr $ra
            return True
    # Also accept explicit stack prologue anywhere aligned
    w0 = img.read_u32(addr)
    if w0 is not None and (w0 & 0xFFFF8000) == 0x27BD8000:
        return True
    return False
