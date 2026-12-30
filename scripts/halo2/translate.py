#!/usr/bin/env python3
"""Translate Halo 2's unbiased arm64-32 static ELF into Apple Mach-O ARM64 assembly.

Modeled directly on HaloPad's proven scripts/xbox/translate.py (no JIT, no
runtime mprotect(PROT_EXEC), works identically on Mac Catalyst, iOS Simulator,
and physical iPhone/iPad):

- Guest memory is a single 4 GiB-aligned reservation whose base lives in x28.
- Every load/store through a general register becomes `add x27, x28, wN, uxtw`
  and accesses `[x27, ...]`; stack accesses through `sp` stay untouched because
  `sp` is a real host pointer inside the 4 GiB window.
- `adrp`/`adr` become 32-bit guest constants (`movz`/`movk`).
- Direct branches target translated labels (`L_<addr>`) or direct host import
  thunks (`_h2_imp_<index>`) for stand-in stubs.
- Indirect branches (`blr`/`br`) dispatch through `_h2_dispatch`, which checks
  both synthetic host COM callback IDs (0x1e000000..0x1e001000) and the
  zero-relocation 32-bit offset table `_h2_table` in `__TEXT,__text`.
- Also emits `_h2_dispatch_lookup(uint32_t guest_pc)` for host->guest callbacks.
"""
import argparse
import re
import subprocess
import sys

MEM = re.compile(r"\[(x\d+|sp)((?:, [^\]]*)?)\](!?)")
ADDR = re.compile(r"0x([0-9a-f]+)(?: <[^>]*>)?")
LINE = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)(?:\s+(.*))?$")

BRANCH_LABEL = {"b", "bl", "cbz", "cbnz"}
INVERT_TB = {"tbz": "tbnz", "tbnz": "tbz"}
SP_READERS = {"add", "sub", "mov", "and", "orr", "adds", "subs"}

# Conservative register-write classification for safe intra-block x27 base reuse.
NO_GPR_WRITE_OPS = {
    "cmp", "cmn", "ccmp", "ccmn", "tst", "fcmp", "fcmpe", "fccmp", "fccmpe",
    "str", "strb", "strh", "stur", "sturb", "sturh", "stp", "stnp",
    "stlr", "stlrb", "stlrh", "prfm", "nop",
}
DST0_ONLY_OPS = {
    "ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "ldrsw",
    "ldur", "ldurb", "ldurh", "ldursb", "ldursh", "ldursw",
    "ldar", "ldarb", "ldarh",
    "add", "adds", "sub", "subs", "and", "ands", "orr", "orn", "eor", "eon", "bic", "bics",
    "mov", "movz", "movk", "movn", "mvn", "neg", "negs", "lsl", "lsr", "asr", "ror",
    "ubfm", "sbfm", "bfm", "extr", "bfi", "bfxil", "ubfx", "sbfx", "sbfiz", "ubfiz",
    "csel", "csinc", "csinv", "csneg", "cset", "csetm", "cinc", "cinv", "cneg",
    "mul", "madd", "msub", "mneg", "umull", "smull", "umaddl", "smaddl", "umsubl", "smsubl",
    "udiv", "sdiv", "uxtb", "uxth", "sxtb", "sxth", "sxtw",
    "clz", "rbit", "rev", "rev16", "rev32", "adrp", "adr",
    "fmov", "fcvt", "fcvtzs", "fcvtzu", "fcvtas", "fcvtau", "fcvtms", "fcvtmu",
    "fcvtns", "fcvtnu", "fcvtps", "fcvtpu", "scvtf", "ucvtf",
    "fadd", "fsub", "fmul", "fdiv", "fmadd", "fmsub", "fnmadd", "fnmsub", "fnmul",
    "fabs", "fneg", "fsqrt", "fcsel", "fmin", "fmax", "fminnm", "fmaxnm",
    "dup", "ins", "umov", "smov", "movi", "mvni",
}


def gpr_index(tok):
    tok = tok.strip()
    if len(tok) >= 2 and tok[0] in ("x", "w") and tok[1:].isdigit():
        return int(tok[1:])
    return None


def is_vec_reg(tok):
    tok = tok.strip()
    return bool(tok) and tok[0] in ("v", "q", "d", "s", "h", "b")


def asm_sym(name):
    return name if re.fullmatch(r"[A-Za-z_.$][A-Za-z0-9_.$]*", name) else ('"' + name + '"')


def lab(address):
    return "L_%x" % address


def movc(reg32, value):
    value &= 0xFFFFFFFF
    out = ["\tmovz\t%s, #0x%x" % (reg32, value & 0xFFFF)]
    if value >> 16:
        out.append("\tmovk\t%s, #0x%x, lsl #16" % (reg32, value >> 16))
    return out


def w(reg):
    return "w" + reg[1:] if reg.startswith("x") else reg


def symbols(elf, llvm):
    out = subprocess.run([llvm + "/llvm-nm", "--defined-only", "--no-demangle", elf], check=True,
                         capture_output=True, text=True).stdout
    table = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            table.setdefault(parts[2], int(parts[0], 16))
    return table


def text_range(elf, llvm):
    """Return the combined address range covering all executable SHF_EXECINSTR sections."""
    out = subprocess.run([llvm + "/llvm-readelf", "-S", "-W", elf], check=True,
                         capture_output=True, text=True).stdout
    sections = []
    for line in out.splitlines():
        m = re.match(r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+[0-9a-f]+\s+(\S+)", line)
        if not m:
            continue
        name, addr_s, size_s, flags = m.groups()
        if "X" in flags:
            addr, size = int(addr_s, 16), int(size_s, 16)
            if size:
                sections.append((name, addr, addr + size))
    if not sections:
        raise SystemExit("no executable sections in " + elf)
    return min(s[1] for s in sections), max(s[2] for s in sections), [s[0] for s in sections]


class Translator:
    def __init__(self, imports, barrier_addrs=None):
        self.imports = imports  # guest address -> target asm symbol
        self.barrier_addrs = barrier_addrs if barrier_addrs is not None else set()
        self.cached_base = None  # GPR index N currently held in x27 = x28 + uxtw(wN)
        self.x27_saved = 0
        self.out = []

    def emit(self, *lines):
        self.out.extend(lines)

    def invalidate_cache(self):
        self.cached_base = None

    def update_cache_for_write(self, op, args):
        if self.cached_base is None:
            return
        if op in NO_GPR_WRITE_OPS:
            return
        ops = [p.strip() for p in args.split(",")] if args else []
        if op in ("ldp", "ldnp") and len(ops) >= 2:
            if gpr_index(ops[0]) == self.cached_base or gpr_index(ops[1]) == self.cached_base:
                self.cached_base = None
            return
        if op in DST0_ONLY_OPS and ops:
            if not is_vec_reg(ops[0]) and gpr_index(ops[0]) == self.cached_base:
                self.cached_base = None
            return
        if ops and is_vec_reg(ops[0]):
            return
        self.cached_base = None

    def target(self, text):
        clean = text.split(" <", 1)[0]
        match = list(ADDR.finditer(clean))[-1]
        return int(match.group(1), 16), match

    def instruction(self, address, op, args):
        args = (args or "").split("//")[0].strip()
        if address in self.barrier_addrs:
            self.cached_base = None
        if op == "nop":
            return
        if op in ("adrp", "adr"):
            dest, rest = args.split(", ", 1)
            value, _ = self.target(rest)
            self.emit(*movc(w(dest), value))
            if gpr_index(dest) == self.cached_base:
                self.cached_base = None
            return
        if op in BRANCH_LABEL or op.startswith("b."):
            if op in ("b", "bl"):
                self.cached_base = None
            value, match = self.target(args)
            sym = self.imports.get(value)
            if sym and op in ("b", "bl"):
                self.emit("\t%s\t%s" % (op, asm_sym(sym)))
            else:
                self.emit("\t%s\t%s" % (op, args[:match.start()] + lab(value)))
            return
        if op in INVERT_TB:
            value, match = self.target(args)
            skip = "L_%x_s" % address
            self.emit("\t%s\t%s%s" % (INVERT_TB[op], args[:match.start()], skip),
                      "\tb\t" + lab(value), skip + ":")
            return
        if op in ("blr", "br"):
            self.cached_base = None
            reg = args.strip()
            if reg == "x30":
                self.emit("\t%s\tx30" % op)
            else:
                self.emit("\tmov\tw27, %s" % w(reg),
                          "\t%s\t_h2_dispatch" % ("bl" if op == "blr" else "b"))
            return
        if op == "ret":
            self.cached_base = None
            self.emit("\tret" if args in ("", "x30") else "\tret\t" + args)
            return
        if op in ("ldr", "ldrsw", "prfm") and "[" not in args and "0x" in args:
            # PC-relative literal load: load 32-bit guest address into x27 and dereference x28 + x27.
            self.cached_base = None
            dest, rest = args.split(", ", 1)
            value, _ = self.target(rest)
            self.emit(*movc("w27", value), "\tadd\tx27, x28, w27, uxtw", "\t%s\t%s, [x27]" % (op, dest))
            return
        match = MEM.search(args)
        if match:
            base, rest, bang = match.group(1), match.group(2), match.group(3)
            if base == "sp":
                self.emit("\t%s\t%s" % (op, args))
                self.update_cache_for_write(op, args)
                return
            post = args[match.end():].startswith(",")
            bnum = int(base[1:])
            new = args[:match.start()] + "[x27%s]%s" % (rest, bang) + args[match.end():]
            if self.cached_base == bnum and not bang and not post:
                self.x27_saved += 1
                self.emit("\t%s\t%s" % (op, new))
            else:
                self.emit("\tadd\tx27, x28, %s, uxtw" % w(base), "\t%s\t%s" % (op, new))
                self.cached_base = None if (bang or post) else bnum
            if bang or post:
                self.emit("\tmov\t%s, w27" % w(base))
                self.cached_base = None
            else:
                self.update_cache_for_write(op, args)
            return
        operands = [part.strip() for part in args.split(",")] if args else []
        if operands and op in SP_READERS:
            dest = operands[0]
            if dest == "sp" and "sp" not in operands[1:]:
                self.cached_base = None
                source = operands[1]
                rest = args.split(",", 2)[2] if len(operands) > 2 else None
                self.emit("\tadd\tx27, x28, %s, uxtw" % w(source),
                          "\t%s\tsp, x27%s" % (op, "," + rest if rest else ""))
                return
            if dest != "sp" and "sp" in operands[1:]:
                self.emit("\t%s\t%s" % (op, args), "\tmov\t%s, %s" % (w(dest), w(dest)))
                if gpr_index(dest) == self.cached_base:
                    self.cached_base = None
                return
        if re.search(r"\b[xw]2[78]\b", args):
            raise SystemExit("guest uses reserved register at %x: %s %s" % (address, op, args))
        self.emit("\t%s\t%s" % (op, args) if args else "\t" + op)
        self.update_cache_for_write(op, args)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("elf")
    parser.add_argument("out")
    parser.add_argument("--llvm-bin", default="/opt/homebrew/opt/llvm@22/bin")
    parser.add_argument("--import-map", required=True,
                        help="TSV file mapping guest_standin_name<TAB>apple_asm_symbol")
    options = parser.parse_args()

    syms = symbols(options.elf, options.llvm_bin)
    imports = {}
    missing_syms = {}
    with open(options.import_map) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            guest_name = parts[0]
            host_sym = parts[1] if len(parts) > 1 else None
            if guest_name not in syms:
                continue
            addr = syms[guest_name]
            if host_sym:
                imports[addr] = host_sym
            else:
                missing_syms[addr] = guest_name

    # Route guest mem/string helpers to Apple Silicon native wrappers in h2_runtime.s
    # instead of translated per-byte x27/x28 loops.
    for gname, hsym in (
        ("memcpy", "_h2_guest_memmove"),
        ("memmove", "_h2_guest_memmove"),
        ("memset", "_h2_guest_memset"),
        ("memcmp", "_h2_guest_memcmp"),
        ("strlen", "_h2_guest_strlen"),
        ("strcpy", "_h2_guest_strcpy"),
        ("strncpy", "_h2_guest_strncpy"),
        ("strcmp", "_h2_guest_strcmp"),
        ("strncmp", "_h2_guest_strncmp"),
        ("strchr", "_h2_guest_strchr"),
    ):
        if gname in syms:
            imports[syms[gname]] = hsym

    text_start, text_end, exec_sections = text_range(options.elf, options.llvm_bin)
    text_size = text_end - text_start

    cmd = [options.llvm_bin + "/llvm-objdump", "-d", "--no-show-raw-insn"]
    for sec in exec_sections:
        cmd.append("--section=" + sec)
    cmd.append(options.elf)
    dis = subprocess.run(cmd, check=True, capture_output=True, text=True)

    decoded = []
    barrier_addrs = set(syms.values())
    for raw in dis.stdout.splitlines():
        match = LINE.match(raw)
        if not match:
            continue
        address = int(match.group(1), 16)
        if not (text_start <= address < text_end):
            continue
        op = match.group(2)
        args = (match.group(3) or "").split("//")[0].strip()
        decoded.append((address, op, args))
        if op in BRANCH_LABEL or op in INVERT_TB or op.startswith("b."):
            clean = args.split(" <", 1)[0]
            ms = list(ADDR.finditer(clean))
            if ms:
                barrier_addrs.add(int(ms[-1].group(1), 16))

    t = Translator(imports, barrier_addrs=barrier_addrs)
    seen = []
    for address, op, args in decoded:
        seen.append(address)
        t.emit(lab(address) + ":")
        if address in imports:
            t.invalidate_cache()
            t.emit("\tb\t" + asm_sym(imports[address]))
            continue
        if address in missing_syms:
            t.invalidate_cache()
            t.emit(*movc("w0", address), "\tb\t_h2_missing_import")
            continue
        t.instruction(address, op, args)

    with open(options.out, "w") as out:
        out.write("// generated by scripts/halo2/translate.py; do not edit or share\n")
        out.write("\t.text\n\t.p2align 2\n\t.globl _h2_text\n_h2_text:\n")
        out.write("\n".join(t.out))
        out.write("\nL_trap:\n\tmov\tw0, w27\n\tb\t_h2_bad_transfer\n")
        # _h2_guest_dispatch: w27 = guest code address; branches to its translation
        out.write("\t.globl _h2_guest_dispatch\n\t.p2align 2\n_h2_guest_dispatch:\n")
        out.write("\n".join(movc("w16", text_start)) + "\n")
        out.write("\tsub\tw16, w27, w16\n")
        out.write("\n".join(movc("w17", text_size)) + "\n")
        out.write("\tcmp\tw16, w17\n\tb.hs\tL_trap\n\ttst\tw16, #3\n\tb.ne\tL_trap\n")
        out.write("\tadrp\tx17, _h2_table@PAGE\n\tadd\tx17, x17, _h2_table@PAGEOFF\n")
        out.write("\tldrsw\tx16, [x17, w16, uxtw]\n\tadd\tx16, x17, x16\n\tbr\tx16\n")
        # void *h2_dispatch_lookup(uint32_t guest_pc): returns translated code address,
        # synthetic host callback pointer (0x1e000000..0x1e000fff), or NULL.
        out.write("\t.globl _h2_dispatch_lookup\n\t.p2align 2\n_h2_dispatch_lookup:\n")
        out.write("\tcbz\tw0, L_lookup_null\n")
        out.write("\tmovz\tw16, #0x1e00, lsl #16\n")
        out.write("\tsub\tw17, w0, w16\n")
        out.write("\tcmp\tw17, #0x1000\n\tb.hs\tL_lookup_guest\n")
        out.write("\ttst\tw17, #3\n\tb.ne\tL_lookup_null\n")
        out.write("\tlsr\tw17, w17, #2\n")
        out.write("\tadrp\tx16, _h2_host_callbacks@PAGE\n\tadd\tx16, x16, _h2_host_callbacks@PAGEOFF\n")
        out.write("\tldr\tx0, [x16, x17, lsl #3]\n\tret\n")
        out.write("L_lookup_guest:\n")
        out.write("\n".join(movc("w16", text_start)) + "\n")
        out.write("\tsub\tw16, w0, w16\n")
        out.write("\n".join(movc("w17", text_size)) + "\n")
        out.write("\tcmp\tw16, w17\n\tb.hs\tL_lookup_null\n\ttst\tw16, #3\n\tb.ne\tL_lookup_null\n")
        out.write("\tadrp\tx17, _h2_table@PAGE\n\tadd\tx17, x17, _h2_table@PAGEOFF\n")
        out.write("\tldrsw\tx16, [x17, w16, uxtw]\n\tadd\tx0, x17, x16\n\tret\n")
        out.write("L_lookup_null:\n\tmov\tx0, #0\n\tret\n")
        # Zero-relocation 32-bit offset table in __text
        out.write("\t.p2align 2\n\t.globl _h2_table\n_h2_table:\n")
        out.write("\t.set\tLd_trap, L_trap - _h2_table\n")
        valid = set(seen)
        for slot in range(text_start, text_end, 4):
            if slot in valid:
                offset = "Ld" + lab(slot)[1:]
                out.write("\t.set\t%s, %s - _h2_table\n" % (offset, lab(slot)))
            else:
                offset = "Ld_trap"
            out.write("\t.long\t%s\n" % offset)
        out.write("\t.globl _h2_text_start\n\t.set _h2_text_start, 0x%x\n" % text_start)
        out.write("\t.globl _h2_text_slots\n\t.set _h2_text_slots, %d\n" % (text_size // 4))
    print("translated %d instructions, %d imports, %d missing stubs, %d redundant add x27 elided" % (
        len(seen), len(imports), len(missing_syms), t.x27_saved))


if __name__ == "__main__":
    main()
