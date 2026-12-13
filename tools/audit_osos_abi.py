#!/usr/bin/env python3
"""Audit OSOS 2.0.5 ABI for ARM926EJ-S Thumb-interworking hazards and verify RVX site table."""

from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Set, Tuple

DRAM_CODE_LIMIT = 0x08900000
IRAM_START = 0x22000000
IRAM_END = 0x22010000
LDR_PC_PC_MINUS_4 = 0xE51FF004
POP_PC_WORD = 0xE49DF004
# OSOS 2.0.5 SetLanguage and ApplyLanguage restore the caller's LR and
# tail-dispatch through the same service (constructor 0x0824fa6c, slot +0x24).
# Follow that method just like a direct branch, not a return to the caller.
INDIRECT_TAIL_SLOTS = {
    0x081E22E8: 0x089AF660 + 0x24,
    0x081E3950: 0x089AF660 + 0x24,
}


@dataclass
class ElfSection:
    name: str
    vma: int
    file_offset: int
    size: int


@dataclass
class ElfImage:
    data: bytes
    sections: List[ElfSection]

    @classmethod
    def load(cls, path: Path) -> "ElfImage":
        raw = path.read_bytes()
        if len(raw) < 52 or raw[:4] != b"\x7fELF":
            raise ValueError(f"{path}: not an ELF file")
        if raw[4] != 1 or raw[5] != 1:
            raise ValueError(f"{path}: expected 32-bit little-endian ELF")
        e_shoff = struct.unpack_from("<I", raw, 32)[0]
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", raw, 46)
        shstr_off = struct.unpack_from(
            "<I", raw, e_shoff + e_shstrndx * e_shentsize + 16
        )[0]
        sections: List[ElfSection] = []
        for idx in range(e_shnum):
            off = e_shoff + idx * e_shentsize
            sh_name, sh_type, _sh_flags, sh_addr, sh_offset, sh_size = (
                struct.unpack_from("<IIIIII", raw, off)
            )
            if sh_type == 1 and sh_size > 0:  # SHT_PROGBITS
                end = raw.index(b"\x00", shstr_off + sh_name)
                name = raw[shstr_off + sh_name : end].decode("ascii", errors="replace")
                sections.append(
                    ElfSection(
                        name=name, vma=sh_addr, file_offset=sh_offset, size=sh_size
                    )
                )
        return cls(data=raw, sections=sections)

    def read_u32(self, addr: int) -> Optional[int]:
        for sec in self.sections:
            if sec.vma <= addr and addr + 4 <= sec.vma + sec.size:
                return struct.unpack_from(
                    "<I", self.data, sec.file_offset + (addr - sec.vma)
                )[0]
        return None


@dataclass
class SiteEntry:
    line_no: int
    site_id: int
    address: int
    expected: int
    kind: str
    name: str


@dataclass
class FunctionProto:
    return_type: str
    name: str
    params: str


@dataclass
class HazardFinding:
    kind: str
    pc: int
    detail: str


@dataclass
class SymbolAudit:
    address: int
    names: List[str]
    hazards: List[HazardFinding] = field(default_factory=list)


def parse_sdk_header(
    path: Path,
) -> Tuple[List[Tuple[str, int]], Dict[str, FunctionProto], Set[str]]:
    text = path.read_text(encoding="utf-8")
    addrs = [
        (m.group(1), int(m.group(2), 16))
        for m in re.finditer(r"^#define\s+ADDR_(\w+)\s+(0x[0-9a-fA-F]+)", text, re.M)
    ]

    proto_section = text.split("#define ADDR_", 1)[0]
    extern_vars = set(
        re.findall(r"^extern\s+[^;]+\b(\w+)\s*(?:\[[^\]]*\])?\s*;", proto_section, re.M)
    )

    decls: List[str] = []
    buf: List[str] = []
    for raw_line in proto_section.splitlines():
        s = raw_line.strip()
        if (
            not s
            or s.startswith("#")
            or s.startswith("/*")
            or s.startswith("*")
            or (s.startswith("struct ") and s.endswith(";"))
            or s.startswith("extern ")
        ):
            continue
        buf.append(s)
        if s.endswith(";"):
            decls.append(" ".join(buf))
            buf.clear()

    func_re = re.compile(r"^(.+?)\b(\w+)\s*\((.*)\)\s*;$")
    protos: Dict[str, FunctionProto] = {}
    for decl in decls:
        m = func_re.match(decl)
        if m:
            protos[m.group(2)] = FunctionProto(
                return_type=m.group(1).strip(),
                name=m.group(2),
                params=m.group(3).strip(),
            )
    return addrs, protos, extern_vars


def parse_site_table(path: Path) -> List[SiteEntry]:
    entry_re = re.compile(
        r"^\s*\{\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,"
        r"\s*(\w+)\s*,\s*\d+\s*,\s*(?:0x[0-9a-fA-F]+|\d+)\s*,\s*(?:0x[0-9a-fA-F]+|\d+)\s*\}"
        r"\s*,?\s*(?:/\*\s*([^*]+?)\s*\*/)?\s*$"
    )
    entries: List[SiteEntry] = []
    for line_no, raw_line in enumerate(
        path.read_text(encoding="utf-8").splitlines(), start=1
    ):
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("/*") or stripped.startswith("//"):
            continue
        m = entry_re.match(raw_line)
        if not m:
            raise ValueError(
                f"{path}:{line_no}: failed to parse site_table entry: {stripped}"
            )
        entries.append(
            SiteEntry(
                line_no=line_no,
                site_id=int(m.group(1), 16),
                address=int(m.group(2), 16),
                expected=int(m.group(3), 16),
                kind=m.group(4),
                name=(m.group(5) or f"site_{m.group(1)}").strip(),
            )
        )
    return entries


def verify_site_table(elf: ElfImage, entries: Sequence[SiteEntry]) -> List[str]:
    errors: List[str] = []
    for entry in entries:
        actual = elf.read_u32(entry.address)
        if actual is None:
            errors.append(
                f"site_table:{entry.line_no} {entry.name} @ 0x{entry.address:08x}: "
                f"address not mapped in osos.elf (expected 0x{entry.expected:08x})"
            )
        elif actual != entry.expected:
            errors.append(
                f"site_table:{entry.line_no} {entry.name} @ 0x{entry.address:08x}: "
                f"word mismatch: expected 0x{entry.expected:08x}, got 0x{actual:08x}"
            )
    return errors


def disassemble_elf(
    objdump: Path, elf_path: Path, dram_start: int, dram_stop: int
) -> Dict[int, Tuple[int, str, str]]:
    ins_re = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+(\S+)(?:\s+(.*))?$")
    disasm: Dict[int, Tuple[int, str, str]] = {}

    cmds = [
        [
            str(objdump),
            "-d",
            f"--start-address=0x{dram_start:08x}",
            f"--stop-address=0x{dram_stop:08x}",
            str(elf_path),
        ],
        [str(objdump), "-d", "-j", ".iram", str(elf_path)],
    ]
    for cmd in cmds:
        proc = subprocess.run(cmd, capture_output=True, text=True, check=True)
        for line in proc.stdout.splitlines():
            m = ins_re.match(line)
            if m:
                addr = int(m.group(1), 16)
                word = int(m.group(2), 16)
                mnem = m.group(3)
                ops = (m.group(4) or "").split(";", 1)[0].strip()
                disasm[addr] = (word, mnem, ops)
    return disasm


def _decode_branch_target(pc: int, word: int) -> Optional[int]:
    cond = (word >> 28) & 0xF
    if cond != 0xF and ((word >> 24) & 0xF) == 0xA:
        imm24 = word & 0x00FFFFFF
        if imm24 & 0x00800000:
            imm24 -= 0x01000000
        return (pc + 8 + (imm24 << 2)) & 0xFFFFFFFF
    return None


def _is_mov_pc(word: int, mnem: str) -> bool:
    cond = (word >> 28) & 0xF
    return (
        cond != 0xF
        and ((word >> 25) & 0x7) in (0, 1)
        and ((word >> 21) & 0xF) == 0xD
        and ((word >> 12) & 0xF) == 15
        and mnem.startswith("mov")
    )


def _is_non_pop_ldr_pc(mnem: str, ops: str) -> bool:
    return (
        mnem.startswith("ldr")
        and not mnem.startswith(("ldrb", "ldrh", "ldrs", "ldrd"))
        and ops.startswith("pc,")
    )


def _is_unconditional_return(word: int) -> bool:
    cond = (word >> 28) & 0xF
    if cond != 0xE:
        return False
    # bx Rn
    if (word & 0x0FFFFFF0) == 0x012FFF10:
        return True
    # pop {pc} (ldr pc, [sp], #4)
    if word == POP_PC_WORD:
        return True
    # ldm / pop with pc
    if ((word >> 25) & 0x7) == 4 and (word & (1 << 20)) and (word & (1 << 15)):
        return True
    return False


def find_non_interworking_iram_thunks(
    elf: ElfImage, disasm: Dict[int, Tuple[int, str, str]]
) -> Dict[int, Tuple[int, List[HazardFinding]]]:
    bad_thunks: Dict[int, Tuple[int, List[HazardFinding]]] = {}
    for addr, (word, _mnem, _ops) in disasm.items():
        if word != LDR_PC_PC_MINUS_4 or addr >= DRAM_CODE_LIMIT:
            continue
        target = elf.read_u32(addr + 4)
        if target is None or not (IRAM_START <= target < IRAM_END):
            continue
        visited: Set[int] = set()
        queue = [target]
        hazards: List[HazardFinding] = []
        while queue and len(visited) < 512:
            pc = queue.pop(0)
            if pc in visited or pc not in disasm:
                continue
            visited.add(pc)
            w, mnem, ops = disasm[pc]
            cond = (w >> 28) & 0xF
            is_uncond = cond == 0xE
            if _is_mov_pc(w, mnem):
                hazards.append(HazardFinding("mov_pc", pc, f"{mnem} {ops}"))
                if is_uncond:
                    continue
            if _is_unconditional_return(w):
                continue
            tgt = _decode_branch_target(pc, w)
            if tgt is not None:
                if IRAM_START <= tgt < IRAM_END:
                    queue.append(tgt)
                if is_uncond:
                    continue
            queue.append(pc + 4)
        if hazards:
            bad_thunks[addr] = (target, hazards)
    return bad_thunks


def audit_function_entry(
    entry: int,
    elf: ElfImage,
    disasm: Dict[int, Tuple[int, str, str]],
    bad_thunks: Dict[int, Tuple[int, List[HazardFinding]]],
    max_nodes: int = 4096,
) -> List[HazardFinding]:
    visited: Set[int] = set()
    queue = [entry]
    findings: List[HazardFinding] = []
    seen_findings: Set[Tuple[str, int]] = set()

    def record(kind: str, pc: int, detail: str) -> None:
        key = (kind, pc)
        if key not in seen_findings:
            seen_findings.add(key)
            findings.append(HazardFinding(kind=kind, pc=pc, detail=detail))

    while queue and len(visited) < max_nodes:
        pc = queue.pop(0)
        if pc in visited or pc not in disasm:
            continue
        visited.add(pc)
        word, mnem, ops = disasm[pc]
        cond = (word >> 28) & 0xF
        is_uncond = cond == 0xE

        if word == LDR_PC_PC_MINUS_4:
            target = elf.read_u32(pc + 4)
            if target is not None:
                if pc == entry:
                    record("ldr_pc_thunk", pc, f"ldr pc, [pc, #-4] -> 0x{target:08x}")
                if target in disasm:
                    queue.append(target)
            continue

        if _is_mov_pc(word, mnem):
            record("mov_pc", pc, f"{mnem} {ops}")
            if is_uncond:
                continue

        if _is_non_pop_ldr_pc(mnem, ops):
            record("ldr_pc", pc, f"{mnem} {ops}")
            if is_uncond:
                continue

        # Expand ARM switch-table entries following `add<cc> pc, pc, rN, lsl #2`.
        if mnem.startswith("add") and ops.startswith("pc, pc,") and "lsl #2" in ops:
            tbl_pc = pc + 8
            for _ in range(128):
                item = disasm.get(tbl_pc)
                if item is None:
                    break
                tw = item[0]
                if ((tw >> 28) & 0xF) == 0xE and ((tw >> 24) & 0xF) == 0xA:
                    queue.append(tbl_pc)
                    tbl_pc += 4
                else:
                    break

        if pc in INDIRECT_TAIL_SLOTS:
            target = elf.read_u32(INDIRECT_TAIL_SLOTS[pc])
            if word != 0xE12FFF11 or target not in disasm:  # bx r1
                raise ValueError(f"unresolved OSOS indirect tail call at 0x{pc:08x}")
            queue.append(target)
            continue

        if _is_unconditional_return(word):
            continue

        tgt = _decode_branch_target(pc, word)
        if tgt is not None:
            if tgt in bad_thunks:
                iram_tgt = bad_thunks[tgt][0]
                record(
                    "tail_non_interworking_thunk",
                    pc,
                    f"{mnem} 0x{tgt:08x} -> 0x{iram_tgt:08x}",
                )
            elif tgt in disasm:
                queue.append(tgt)
            if is_uncond:
                continue

        queue.append(pc + 4)

    return findings


def _extract_param_names(params: str) -> Optional[List[str]]:
    if not params or params == "void":
        return []
    if "..." in params:
        return None
    names: List[str] = []
    for idx, part in enumerate(params.split(",")):
        p = part.strip()
        # Strip array suffix e.g. uint32_t out_fields[6]
        p = re.sub(r"\[[^\]]*\]$", "", p).strip()
        m = re.search(r"(\w+)\s*$", p)
        if not m:
            names.append(f"arg{idx}")
        else:
            names.append(m.group(1))
    return names


def _collect_struct_forwards(
    audits: Sequence[SymbolAudit], protos: Dict[str, FunctionProto]
) -> List[str]:
    structs: Set[str] = set()
    for audit in audits:
        for name in audit.names:
            proto = protos.get(name)
            if not proto:
                continue
            for m in re.finditer(
                r"\bstruct\s+(\w+)\b", proto.return_type + " " + proto.params
            ):
                structs.add(m.group(1))
    return sorted(structs)


def generate_veneers_header(
    out_path: Path,
    audits: Sequence[SymbolAudit],
    protos: Dict[str, FunctionProto],
    audited_count: int,
    verified_sites: int,
) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    structs = _collect_struct_forwards(audits, protos)
    symbol_count = sum(len(a.names) for a in audits)

    lines: List[str] = [
        "/* SPDX-License-Identifier: GPL-3.0-only */",
        "/*",
        " * AUTO-GENERATED by tools/audit_osos_abi.py — DO NOT EDIT BY HAND.",
        f" * Audited {audited_count} OSOS 2.0.5 DRAM symbols (< 0x{DRAM_CODE_LIMIT:08x});",
        f" * verified {verified_sites} RVX site_table.inc words;",
        f" * detected {symbol_count} ARM926EJ-S Thumb-interworking hazard symbol(s).",
        " */",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "#ifndef RV_ARM",
        "#if defined(__arm__) && !defined(__thumb2__)",
        '#define RV_ARM __attribute__((target("arm"), noinline, optimize("no-optimize-sibling-calls")))',
        "#else",
        "#define RV_ARM",
        "#endif",
        "#endif",
        "",
        "#ifndef OSOS_VENEER_UNUSED",
        "#if defined(__GNUC__) || defined(__clang__)",
        "#define OSOS_VENEER_UNUSED __attribute__((unused))",
        "#else",
        "#define OSOS_VENEER_UNUSED",
        "#endif",
        "#endif",
        "",
        f"#define OSOS_NON_INTERWORKING_COUNT {symbol_count}u",
        "",
    ]

    if structs:
        for s in structs:
            lines.append(f"struct {s};")
        lines.append("")

    for audit in audits:
        hazard_desc = "; ".join(
            f"{h.kind}@0x{h.pc:08x}({h.detail})" for h in audit.hazards[:3]
        )
        for name in audit.names:
            lines.append(f"/* {name} @ 0x{audit.address:08x}: {hazard_desc} */")
            lines.append(f"#define OSOS_NEEDS_ARM_VENEER_{name} 1")
            lines.append(f"#define OSOS_VENEER_ADDR_{name} 0x{audit.address:08x}u")
            proto = protos.get(name)
            if proto is None:
                lines.append(
                    f"/* No C prototype in osos-2.0.5.h; invoke 0x{audit.address:08x}u from an RV_ARM function. */"
                )
                lines.append(f"typedef void (*osos_veneer_raw_{name}_fn)(void);")
                lines.append("")
                continue

            arg_names = _extract_param_names(proto.params)
            if arg_names is None:
                lines.append(
                    f"/* Variadic function ({proto.return_type} {name}({proto.params})): "
                    "call from an RV_ARM wrapper without tail-call optimization. */"
                )
                lines.append(
                    f"typedef {proto.return_type} (*osos_veneer_{name}_fn)({proto.params});"
                )
                lines.append("")
                continue

            ret_sep = "" if proto.return_type.endswith("*") else " "
            params_decl = proto.params if proto.params else "void"
            call_args = ", ".join(arg_names)
            fn_ptr = f"(({proto.return_type} (*)({params_decl}))(uintptr_t)0x{audit.address:08x}u)"
            lines.append(
                f"static RV_ARM OSOS_VENEER_UNUSED {proto.return_type}{ret_sep}"
                f"osos_veneer_{name}({params_decl})"
            )
            lines.append("{")
            if proto.return_type == "void":
                lines.append(f"    {fn_ptr}({call_args});")
                lines.append("#if defined(__arm__)")
                lines.append('    __asm__ volatile("" ::: "memory");')
                lines.append("#endif")
            else:
                lines.append(
                    f"    {proto.return_type}{ret_sep}res = {fn_ptr}({call_args});"
                )
                lines.append("#if defined(__arm__)")
                lines.append('    __asm__ volatile("" ::: "memory");')
                lines.append("#endif")
                lines.append("    return res;")
            lines.append("}")
            lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")


def main(argv: Optional[Sequence[str]] = None) -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Audit OSOS 2.0.5 ARM926EJ-S Thumb-interworking ABI & verify site_table.inc."
    )
    parser.add_argument(
        "--sdk-header",
        type=Path,
        default=repo_root / "rvx-sdk" / "osos-2.0.5.h",
        help="Path to osos-2.0.5.h",
    )
    parser.add_argument(
        "--site-table",
        type=Path,
        default=repo_root / "payload" / "rvx" / "site_table.inc",
        help="Path to site_table.inc",
    )
    parser.add_argument(
        "--elf",
        type=Path,
        default=repo_root / ".build" / "renew-native-anchors" / "osos.elf",
        help="Path to osos.elf",
    )
    parser.add_argument(
        "--objdump",
        type=Path,
        default=repo_root
        / ".build"
        / "renew-arm-toolchain"
        / "bin"
        / "arm-elf-eabi-objdump",
        help="Path to arm-elf-eabi-objdump",
    )
    parser.add_argument(
        "--generate",
        type=Path,
        default=None,
        help="Generate RV_ARM trampoline header at this path",
    )
    parser.add_argument(
        "--verbose", action="store_true", help="Print all detected hazards"
    )
    args = parser.parse_args(argv)

    elf = ElfImage.load(args.elf)
    site_entries = parse_site_table(args.site_table)
    site_errors = verify_site_table(elf, site_entries)
    if site_errors:
        for err in site_errors:
            print(f"ERROR: {err}", file=sys.stderr)
        print(
            f"FAIL: {len(site_errors)} / {len(site_entries)} site_table.inc entries failed verification.",
            file=sys.stderr,
        )
        return 1

    addrs, protos, extern_vars = parse_sdk_header(args.sdk_header)
    addr_to_names: Dict[int, List[str]] = {}
    for name, addr in addrs:
        if 0x08000000 <= addr < DRAM_CODE_LIMIT and name not in extern_vars:
            addr_to_names.setdefault(addr, []).append(name)

    func_addrs = sorted(addr_to_names.keys())
    if not func_addrs:
        print("ERROR: no OSOS DRAM function addresses parsed", file=sys.stderr)
        return 1

    dram_start = max(0x08000000, (func_addrs[0] & ~0xFFF) - 0x1000)
    dram_stop = min(DRAM_CODE_LIMIT, ((func_addrs[-1] + 0x10000) & ~0xFFF))
    disasm = disassemble_elf(args.objdump, args.elf, dram_start, dram_stop)
    bad_thunks = find_non_interworking_iram_thunks(elf, disasm)

    audits: List[SymbolAudit] = []
    for addr in func_addrs:
        hazards = audit_function_entry(addr, elf, disasm, bad_thunks)
        if hazards:
            audits.append(
                SymbolAudit(address=addr, names=addr_to_names[addr], hazards=hazards)
            )

    total_flagged_symbols = sum(len(a.names) for a in audits)
    print(
        f"OK: verified {len(site_entries)}/{len(site_entries)} site_table.inc words; "
        f"audited {len(func_addrs)} OSOS DRAM functions; "
        f"found {total_flagged_symbols} non-interworking hazard symbol(s) "
        f"(and {len(bad_thunks)} non-interworking IRAM thunks)."
    )

    if args.verbose:
        for audit in audits:
            desc = "; ".join(
                f"{h.kind}@0x{h.pc:08x}({h.detail})" for h in audit.hazards[:3]
            )
            print(f"  0x{audit.address:08x} {', '.join(audit.names)}: {desc}")

    if args.generate is not None:
        generate_veneers_header(
            out_path=args.generate,
            audits=audits,
            protos=protos,
            audited_count=len(func_addrs),
            verified_sites=len(site_entries),
        )
        print(f"Generated {args.generate} ({total_flagged_symbols} symbols).")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
