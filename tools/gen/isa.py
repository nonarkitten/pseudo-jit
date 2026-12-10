"""Every 68K instruction encoding, as one table: what each of the 65,536 opcode words is, which emitter writes its ARM code, and which extension words follow it.

A row is an instruction form as the Motorola manuals write it: a 16-bit pattern, the addressing modes its effective-address fields allow, the emitter, the
operands in the order of their extension words and the first model that has it. `load()` expands the rows into the per-opcode tables the generator uses; no
two rows may claim the same opcode word, and an opcode word no row claims is illegal.

The pattern is 16 characters, most significant bit first:
  0 1      a fixed bit
  s s      the size: 00 byte, 01 word, 10 long (11 is not this form)
  eeeeee   the effective address, mode then register
  EEEEEE   MOVE's destination, register then mode
  c        a condition
  other    a field the form takes any value of (a register, quick data, a displacement)

The extension classes (one byte per opcode: the source class in the high nibble, the destination's in the low one) are those of the runtime's decoder
(`ext_t` in pjit/pjit.c). The source's value reaches the emitter's code in r1, the destination's in r2: the first operand with extension words is the
source unless the row puts its effective address in r2 (`ea_dst`: what the instruction writes, and the operand of TST and of BTST Dn,<ea>), and anything
after the source is the destination.
"""

EXT_NONE, EXT_I16, EXT_I32, EXT_D8_XAREG, EXT_D16_PC, EXT_D8_XPC, EXT_BDISP = range(7)

# the effective-address modes by (mode, register field), register field None = any register
MODES = {
    "Dn": (0, None), "An": (1, None), "(An)": (2, None), "(An)+": (3, None), "-(An)": (4, None), "d16(An)": (5, None), "d8(An,Xn)": (6, None),
    "abs.W": (7, 0), "abs.L": (7, 1), "d16(PC)": (7, 2), "d8(PC,Xn)": (7, 3), "#imm": (7, 4),
}

ALL = frozenset(MODES)
DATA = ALL - {"An"}
MEMORY = DATA - {"Dn"}
CONTROL = frozenset({"(An)", "d16(An)", "d8(An,Xn)", "abs.W", "abs.L", "d16(PC)", "d8(PC,Xn)"})
ALTERABLE = ALL - {"d16(PC)", "d8(PC,Xn)", "#imm"}
DATA_ALT = DATA & ALTERABLE
MEM_ALT = MEMORY & ALTERABLE
CTRL_ALT = CONTROL & ALTERABLE


def mode_name(m, r):
    if m < 7:
        return ("Dn", "An", "(An)", "(An)+", "-(An)", "d16(An)", "d8(An,Xn)")[m]
    return ("abs.W", "abs.L", "d16(PC)", "d8(PC,Xn)", "#imm", None, None, None)[r]


def ea_ext(name, size):
    return {
        "d16(An)": EXT_I16, "d8(An,Xn)": EXT_D8_XAREG, "abs.W": EXT_I16, "abs.L": EXT_I32, "d16(PC)": EXT_D16_PC, "d8(PC,Xn)": EXT_D8_XPC,
        "#imm": EXT_I32 if size == "l" else EXT_I16,
    }.get(name, EXT_NONE)


SIZES = {0: "b", 1: "w", 2: "l"}
MODELS = (68000, 68010, 68020, 68030, 68040, 68060)


class Form:
    """One row: pattern, emitter (a name, a dict by size, or a function of the decoded fields), the modes of `e` and `E`, the operands in extension-word
    order ('imm' = an immediate of the operation's size, 'imm16' = one word whatever the size, 'ea' / 'EA' = the effective addresses, `ea`'s value in r2
    when `ea_dst`, `EA`'s always, 'bdisp' / 'bdisp16' = a branch displacement), the first model, and `when`, a test on the opcode word for what the pattern
    cannot say."""

    def __init__(self, name, pattern, emit, ea=None, EA=None, ops=(), size=None, ea_dst=False, since=68000, sizes="bwl", when=None):
        assert len(pattern) == 16, name
        self.name, self.pattern, self.emit, self.ea, self.EA, self.ops = name, pattern, emit, ea, EA, ops
        self.size, self.ea_dst, self.since, self.sizes, self.when = size, ea_dst, since, sizes, when


def F(*a, **k):
    return Form(*a, **k)


def by_size(b, w, l):
    return {"b": b, "w": w, "l": l}


# ---- the rows: the 68000 ----------------------------------------------------------------------------------------------------------------------------
def _imm_alu(name, bits, emit_bw, emit_l):
    return [
        F(name, "0000" + bits + "sseeeeee", by_size(emit_bw, emit_bw, emit_l), ea=DATA_ALT, ops=("imm", "ea"), ea_dst=True),
    ]


def _alu(name, line, emit):
    """ADD / SUB / AND / OR: <ea>,Dn and Dn,<ea>; `emit(size, mode)` names the emitter."""
    src = ALL if name in ("ADD", "SUB") else DATA
    return [
        F(name, line + "rrr0sseeeeee", emit, ea=src, ops=("ea",)),
        F(name, line + "rrr1sseeeeee", emit, ea=MEM_ALT, ops=("ea",), ea_dst=True),
    ]


def _bw_l(stem):
    return lambda size, mode: f"emit_{stem}{'L' if size == 'l' else 'BW'}"


def _addsub(stem):
    return lambda size, mode: f"emit_{stem}L" if size == "l" else (f"emit_{stem}W" if mode == "An" else f"emit_{stem}BW")


def _cmp(size, mode):
    if size == "l":
        return "emit_CMPL"
    if mode in ("Dn", "An", "(An)", "(An)+") and size == "w":
        return "emit_CMPW"
    if mode in ("Dn", "(An)", "(An)+") and size == "b":
        return "emit_CMPB"
    return "emit_CMPBW"


def _quick(stem):
    return lambda size, mode: f"emit_{stem}L" if size == "l" else (f"emit_{stem}AW" if mode == "An" else f"emit_{stem}BW")


SHIFTS = (("00", "AS"), ("01", "LS"), ("10", "ROX"), ("11", "RO"))

ROWS = (
    _imm_alu("ORI", "0000", "emit_ORIBW", "emit_ORIL")
    + [F("ORI to CCR", "0000000000111100", "emit_ORI_TO_CCR", ops=("imm16",)), F("ORI to SR", "0000000001111100", "emit_ORI_TO_SR", ops=("imm16",))]
    + _imm_alu("ANDI", "0010", "emit_ANDIBW", "emit_ANDIL")
    + [F("ANDI to CCR", "0000001000111100", "emit_ANDI_TO_CCR", ops=("imm16",)), F("ANDI to SR", "0000001001111100", "emit_ANDI_TO_SR", ops=("imm16",))]
    + _imm_alu("SUBI", "0100", "emit_SUBIBW", "emit_SUBIL")
    + _imm_alu("ADDI", "0110", "emit_ADDIBW", "emit_ADDIL")
    + _imm_alu("EORI", "1010", "emit_EORIBW", "emit_EORIL")
    + [F("EORI to CCR", "0000101000111100", "emit_EORI_TO_CCR", ops=("imm16",)), F("EORI to SR", "0000101001111100", "emit_EORI_TO_SR", ops=("imm16",))]
    + _imm_alu("CMPI", "1100", "emit_CMPIBW", "emit_CMPIL")
    + [
        F("BTST", "0000100000eeeeee", "emit_BTST", ea=DATA - {"#imm"}, ops=("imm16", "ea")),
        F("BCHG", "0000100001eeeeee", "emit_BCHG", ea=DATA_ALT, ops=("imm16", "ea"), ea_dst=True),
        F("BCLR", "0000100010eeeeee", "emit_BCLR", ea=DATA_ALT, ops=("imm16", "ea"), ea_dst=True),
        F("BSET", "0000100011eeeeee", "emit_BSET", ea=DATA_ALT, ops=("imm16", "ea"), ea_dst=True),
        F("BTST", "0000rrr100eeeeee", "emit_BTST", ea=DATA, ops=("ea",), ea_dst=True, size="b"),
        F("BCHG", "0000rrr101eeeeee", "emit_BCHG", ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("BCLR", "0000rrr110eeeeee", "emit_BCLR", ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("BSET", "0000rrr111eeeeee", "emit_BSET", ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("MOVEP", "0000rrr1oo001aaa", "emit_MOVEP", ops=("imm16",)),
        # MOVE
        F("MOVE.B", "0001EEEEEEeeeeee", "emit_MOVEB", ea=DATA, EA=DATA_ALT, ops=("ea", "EA"), size="b"),
        F("MOVE.L", "0010EEEEEEeeeeee", "emit_MOVEL", ea=ALL, EA=DATA_ALT, ops=("ea", "EA"), size="l"),
        F("MOVEA.L", "0010rrr001eeeeee", "emit_MOVEAL", ea=ALL, ops=("ea",), size="l"),
        F("MOVE.W", "0011EEEEEEeeeeee", "emit_MOVEW", ea=ALL, EA=DATA_ALT, ops=("ea", "EA"), size="w"),
        F("MOVEA.W", "0011rrr001eeeeee", "emit_MOVEAW", ea=ALL, ops=("ea",), size="w"),
        # line 4
        F("NEGX", "01000000sseeeeee", _bw_l("NEGX"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("MOVE from SR", "0100000011eeeeee", "emit_MOVE_SR_TO", ea=DATA_ALT, ops=("ea",), ea_dst=True, size="w"),
        F("CHK", "0100rrr110eeeeee", "emit_CHK", ea=DATA, ops=("ea",), size="w"),
        F("LEA", "0100rrr111eeeeee", "emit_LEA", ea=CONTROL, ops=("ea",), size="l"),
        F("CLR", "01000010sseeeeee", _bw_l("CLR"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("NEG", "01000100sseeeeee", _bw_l("NEG"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("MOVE to CCR", "0100010011eeeeee", "emit_MOVE_TO_CCR", ea=DATA, ops=("ea",), size="w"),
        F("NOT", "01000110sseeeeee", _bw_l("NOT"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("MOVE to SR", "0100011011eeeeee", "emit_MOVE_TO_SR", ea=DATA, ops=("ea",), size="w"),
        F("NBCD", "0100100000eeeeee", "emit_NBCD", ea=DATA_ALT, ops=("ea",), ea_dst=True, size="b"),
        F("SWAP", "0100100001000rrr", "emit_SWAP"),
        F("PEA", "0100100001eeeeee", "emit_PEA", ea=CONTROL, ops=("ea",), size="l"),
        F("EXT.W", "0100100010000rrr", "emit_EXTW"),
        F("EXT.L", "0100100011000rrr", "emit_EXTL"),
        F("MOVEM", "010010001zeeeeee", "emit_MOVEM", ea=CTRL_ALT | {"-(An)"}, ops=("imm16", "ea"), ea_dst=True),
        F("TST", "01001010sseeeeee", _bw_l("TST"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("TAS", "0100101011eeeeee", "emit_TAS", ea=DATA_ALT, ops=("ea",), ea_dst=True, size="b"),
        F("ILLEGAL", "0100101011111100", "emit_ILLEGAL"),
        F("MOVEM", "010011001zeeeeee", "emit_MOVEM", ea=CONTROL | {"(An)+"}, ops=("imm16", "ea")),
        F("TRAP", "010011100100vvvv", "emit_TRAP"),
        F("LINK", "0100111001010rrr", "emit_LINK", ops=("imm16",)),
        F("UNLK", "0100111001011rrr", "emit_UNLK"),
        F("MOVE to USP", "0100111001100rrr", "emit_MOVE_TO_USP"),
        F("MOVE from USP", "0100111001101rrr", "emit_MOVE_USP_TO"),
        F("RESET", "0100111001110000", "emit_RESET"),
        F("NOP", "0100111001110001", "emit_NOP"),
        F("STOP", "0100111001110010", "emit_STOP", ops=("imm16",)),
        F("RTE", "0100111001110011", "emit_RTE"),
        F("RTS", "0100111001110101", "emit_RTS"),
        F("TRAPV", "0100111001110110", "emit_TRAPV"),
        F("RTR", "0100111001110111", "emit_RTR"),
        F("JSR", "0100111010eeeeee", "emit_JSR", ea=CONTROL, ops=("ea",), size="l"),
        F("JMP", "0100111011eeeeee", "emit_JMP", ea=CONTROL, ops=("ea",), size="l"),
        # line 5
        F("ADDQ", "0101qqq0sseeeeee", _quick("ADDQ"), ea=ALTERABLE, ops=("ea",), ea_dst=True),
        F("SUBQ", "0101qqq1sseeeeee", _quick("SUBQ"), ea=ALTERABLE, ops=("ea",), ea_dst=True),
        F("Scc", "0101cccc11eeeeee", "emit_Scc", ea=DATA_ALT, ops=("ea",), ea_dst=True, size="b"),
        F("DBcc", "0101cccc11001rrr", "emit_DBcc", ops=("imm16",)),
        # line 6
        F("BRA", "01100000dddddddd", "emit_BRA", ops=("bdisp",)),
        F("BSR", "01100001dddddddd", "emit_BSR", ops=("bdisp16",)),
        F("Bcc", "0110ccccdddddddd", "emit_Bcc", ops=("bdisp",), when=lambda op: op >> 8 & 15 >= 2),
        F("MOVEQ", "0111rrr0dddddddd", "emit_MOVEQ"),
        # Native Features (pjit/natfeat.c): two MOVEQ words with bit 8 set, illegal on every 680x0, that ARAnyM's interface gives to the emulator
        F("NF_ID", "0111001100000000", "emit_NATFEAT"),
        F("NF_CALL", "0111001100000001", "emit_NATFEAT"),
        # line 8
        F("DIVU", "1000rrr011eeeeee", "emit_DIVU", ea=DATA, ops=("ea",), size="w"),
        F("SBCD", "1000rrr10000xrrr", "emit_SBCD"),
        F("DIVS", "1000rrr111eeeeee", "emit_DIVS", ea=DATA, ops=("ea",), size="w"),
    ]
    + _alu("OR", "1000", _bw_l("OR"))
    + _alu("SUB", "1001", _addsub("SUB"))
    + [
        F("SUBX", "1001rrr1ss00xrrr", _bw_l("SUBX")),
        F("SUBA", "1001rrrz11eeeeee", lambda size, mode, op: "emit_SUBAL" if op & 0x100 else "emit_SUBAW", ea=ALL, ops=("ea",), sizes="wl"),
        F("line A", "1010xxxxxxxxxxxx", "emit_ALINE"),
        F("CMP", "1011rrr0sseeeeee", _cmp, ea=ALL, ops=("ea",)),
        F("CMPA", "1011rrrz11eeeeee", lambda size, mode, op: "emit_CMPAL" if op & 0x100 else "emit_CMPAW", ea=ALL, ops=("ea",), sizes="wl"),
        F("CMPM", "1011rrr1ss001rrr", by_size("emit_CMPMB", "emit_CMPMW", "emit_CMPML")),
        F("EOR", "1011rrr1sseeeeee", _bw_l("EOR"), ea=DATA_ALT, ops=("ea",), ea_dst=True),
        F("MULU", "1100rrr011eeeeee", "emit_MULU", ea=DATA, ops=("ea",), size="w"),
        F("ABCD", "1100rrr10000xrrr", "emit_ABCD"),
        F("EXG", "1100rrr101000rrr", "emit_EXG"),
        F("EXG", "1100rrr101001rrr", "emit_EXG"),
        F("EXG", "1100rrr110001rrr", "emit_EXG"),
        F("MULS", "1100rrr111eeeeee", "emit_MULS", ea=DATA, ops=("ea",), size="w"),
    ]
    + _alu("AND", "1100", _bw_l("AND"))
    + _alu("ADD", "1101", _addsub("ADD"))
    + [
        F("ADDX", "1101rrr1ss00xrrr", _bw_l("ADDX")),
        F("ADDA", "1101rrrz11eeeeee", lambda size, mode, op: "emit_ADDAL" if op & 0x100 else "emit_ADDAW", ea=ALL, ops=("ea",), sizes="wl"),
    ]
    + [F(n + "d", "1110" + "0" + t + "d11eeeeee", f"emit_{n}d", ea=MEM_ALT, ops=("ea",), ea_dst=True, size="w") for t, n in SHIFTS]
    + [F(n + "d", "1110cccdssi" + t + "rrr", _bw_l(n + "d")) for t, n in SHIFTS]
    + [F("line F", "1111xxxxxxxxxxxx", "emit_FLINE")]
)


# ---- expansion ----------------------------------------------------------------------------------------------------------------------------------------
def _expand(form):
    """Every opcode word the form matches, with its size and the names of its effective-address modes."""
    p = form.pattern
    fixed_mask = sum(1 << (15 - i) for i, c in enumerate(p) if c in "01")
    fixed_val = sum(1 << (15 - i) for i, c in enumerate(p) if c == "1")
    free = [15 - i for i, c in enumerate(p) if c not in "01"]

    def field(op, ch):
        v = 0
        for i, c in enumerate(p):
            if c == ch:
                v = v << 1 | (op >> (15 - i) & 1)
        return v

    for k in range(1 << len(free)):
        op = fixed_val
        for j, b in enumerate(free):
            if k >> j & 1:
                op |= 1 << b
        assert op & fixed_mask == fixed_val
        if form.when and not form.when(op):
            continue
        if "s" in p:
            sz = field(op, "s")
            if sz == 3:
                continue
            size = SIZES[sz]
        elif "z" in p:
            size = "wl"[field(op, "z")]
        else:
            size = form.size
        if form.sizes != "bwl" and size not in form.sizes:
            continue
        mode = MODE = None
        if "e" in p:
            e = field(op, "e")
            mode = mode_name(e >> 3, e & 7)
            if mode is None or mode not in form.ea:
                continue
            if mode == "An" and size == "b":
                continue  # no byte access through an address register
        if "E" in p:
            e = field(op, "E")  # register, then mode
            MODE = mode_name(e & 7, e >> 3)
            if MODE is None or MODE not in form.EA:
                continue
        yield op, size, mode, MODE


def _emitter(form, op, size, mode):
    e = form.emit
    if isinstance(e, str):
        return e
    if isinstance(e, dict):
        return e[size]
    try:
        return e(size, mode)
    except TypeError:
        return e(size, mode, op)


def _ext(form, op, size, mode, MODE):
    classes = []
    for o in form.ops:
        if o == "imm":
            classes.append(EXT_I32 if size == "l" else EXT_I16)
        elif o == "imm16":
            classes.append(EXT_I16)
        elif o == "bdisp":
            classes.append(EXT_BDISP if op & 0xFF == 0 else EXT_NONE)
        elif o == "bdisp16":
            classes.append(EXT_I16 if op & 0xFF == 0 else EXT_NONE)
        elif o == "ea":
            classes.append(("w" if form.ea_dst else "r", ea_ext(mode, size)))
        elif o == "EA":
            classes.append(("w", ea_ext(MODE, size)))
    src = dst = EXT_NONE
    for c in classes:
        role, c = c if isinstance(c, tuple) else ("r", c)
        if c == EXT_NONE:
            continue
        if role == "r" and src == EXT_NONE and dst == EXT_NONE:
            src = c
        else:
            dst = c
    return src << 4 | dst


def load(model=68000):
    """(emitter, ext, form) per opcode word for a model: the emitter's name (None = illegal), the extension-class byte, the row."""
    emit = [None] * 65536
    ext = bytearray(65536)
    form = [None] * 65536
    for f in ROWS:
        if f.since > model:
            continue
        for op, size, mode, MODE in _expand(f):
            assert form[op] is None, "%04X: %s and %s" % (op, form[op].name, f.name)
            form[op] = f
            emit[op] = _emitter(f, op, size, mode)
            ext[op] = _ext(f, op, size, mode, MODE)
    return emit, bytes(ext), form
