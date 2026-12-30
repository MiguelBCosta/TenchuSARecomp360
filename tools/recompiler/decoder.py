"""Complete MIPS-I (R3000A) + COP0 + COP2 (GTE) instruction decoder."""

from dataclasses import dataclass

REG_NAMES = (
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra",
)

SPECIAL_MAP = {
    0x00: "sll",
    0x02: "srl",
    0x03: "sra",
    0x04: "sllv",
    0x06: "srlv",
    0x07: "srav",
    0x08: "jr",
    0x09: "jalr",
    0x0C: "syscall",
    0x0D: "break",
    0x10: "mfhi",
    0x11: "mthi",
    0x12: "mflo",
    0x13: "mtlo",
    0x18: "mult",
    0x19: "multu",
    0x1A: "div",
    0x1B: "divu",
    0x20: "add",
    0x21: "addu",
    0x22: "sub",
    0x23: "subu",
    0x24: "and",
    0x25: "or",
    0x26: "xor",
    0x27: "nor",
    0x2A: "slt",
    0x2B: "sltu",
}

OP_MAP = {
    0x02: "j",
    0x03: "jal",
    0x04: "beq",
    0x05: "bne",
    0x06: "blez",
    0x07: "bgtz",
    0x08: "addi",
    0x09: "addiu",
    0x0A: "slti",
    0x0B: "sltiu",
    0x0C: "andi",
    0x0D: "ori",
    0x0E: "xori",
    0x0F: "lui",
    0x20: "lb",
    0x21: "lh",
    0x22: "lwl",
    0x23: "lw",
    0x24: "lbu",
    0x25: "lhu",
    0x26: "lwr",
    0x28: "sb",
    0x29: "sh",
    0x2A: "swl",
    0x2B: "sw",
    0x2E: "swr",
    0x32: "lwc2",
    0x3A: "swc2",
}

BRANCH_OPS = frozenset({
    "beq", "bne", "blez", "bgtz", "bltz", "bgez", "bltzal", "bgezal",
})
JUMP_OPS = frozenset({"j", "jal", "jr", "jalr"})
CONTROL_FLOW_OPS = BRANCH_OPS | JUMP_OPS
UNCOND_END_OPS = frozenset({"j", "jr"})
LINK_BRANCH_OPS = frozenset({"bltzal", "bgezal"})


@dataclass(slots=True)
class Insn:
    pc: int
    word: int
    op: int
    rs: int
    rt: int
    rd: int
    shamt: int
    funct: int
    uimm: int
    simm: int
    target: int
    mnemonic: str

    @property
    def is_branch(self) -> bool:
        return self.mnemonic in BRANCH_OPS

    @property
    def is_jump(self) -> bool:
        return self.mnemonic in JUMP_OPS

    @property
    def is_control_flow(self) -> bool:
        return self.mnemonic in CONTROL_FLOW_OPS

    @property
    def branch_target(self) -> int:
        return (self.pc + 4 + (self.simm << 2)) & 0xFFFFFFFF


def decode(pc: int, word: int) -> Insn:
    op = (word >> 26) & 0x3F
    rs = (word >> 21) & 0x1F
    rt = (word >> 16) & 0x1F
    rd = (word >> 11) & 0x1F
    shamt = (word >> 6) & 0x1F
    funct = word & 0x3F
    uimm = word & 0xFFFF
    simm = uimm - 0x10000 if (uimm & 0x8000) else uimm
    target = ((pc + 4) & 0xF0000000) | ((word & 0x03FFFFFF) << 2)

    if word == 0:
        mnemonic = "nop"
    elif op == 0:
        mnemonic = SPECIAL_MAP.get(funct, "unknown")
    elif op == 1:
        # On R3000A, bit 0 selects >=0 vs <0, and (rt & 0x1E) == 0x10 selects link.
        if (rt & 0x1E) == 0x10:
            mnemonic = "bgezal" if (rt & 1) else "bltzal"
        else:
            mnemonic = "bgez" if (rt & 1) else "bltz"
    elif op == 0x10:
        if rs == 0x00:
            mnemonic = "mfc0"
        elif rs == 0x02:
            mnemonic = "cfc0"
        elif rs == 0x04:
            mnemonic = "mtc0"
        elif rs == 0x06:
            mnemonic = "ctc0"
        elif (rs & 0x10) and funct == 0x10:
            mnemonic = "rfe"
        elif (rs & 0x10) and funct == 0x01:
            mnemonic = "cop0_nop"
        else:
            mnemonic = "cop0_nop"
    elif op == 0x12:
        if rs == 0x00:
            mnemonic = "mfc2"
        elif rs == 0x02:
            mnemonic = "cfc2"
        elif rs == 0x04:
            mnemonic = "mtc2"
        elif rs == 0x06:
            mnemonic = "ctc2"
        elif rs & 0x10:
            mnemonic = "gte_op"
        else:
            mnemonic = "cop2_nop"
    elif op in OP_MAP:
        mnemonic = OP_MAP[op]
    elif op in (0x11, 0x13, 0x30, 0x31, 0x33, 0x38, 0x39, 0x3B):
        mnemonic = "cop_unused"
    else:
        mnemonic = "unknown"

    return Insn(
        pc=pc,
        word=word,
        op=op,
        rs=rs,
        rt=rt,
        rd=rd,
        shamt=shamt,
        funct=funct,
        uimm=uimm,
        simm=simm,
        target=target,
        mnemonic=mnemonic,
    )
