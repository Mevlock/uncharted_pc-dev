#!/usr/bin/env python3
"""Checks every cheat code site of scripts/cheats.py against the game files: that it can be switched while the game's
threads run (src/runtime_cheats.c).

    python tools/check_cheat_sites.py <game folder> [<game folder> ...]

A game folder holds eboot.bin, big2-ps4_Shipping.elf and big3-ps4_Shipping.elf (one per game code: the 1.00 and the
1.02 builds). Needs the capstone disassembler (pip install capstone); a developer's tool, not used when playing.

For each `code` and `detour` line of the table the game gets (cheats.table_lines):
  bytes       the file holds the off form at the address (the table is only written then);
  decode      both forms decode in a line from the site's first byte to the same instruction boundary past the changed
              bytes, and are the same from there on (the load-time passes read the code in a line; a site's last bytes
              may be the start of an instruction, there to tell the place apart);
  one entry   in the bytes that differ, with the instructions around them (the changed span): the off form has no
              instruction boundary inside the span, and the on form none that is reached by running into it (only
              behind a jump). A thread is then at the span's start or past its end in either form, never inside;
  targets     the addresses the changed instructions jump to (not calls: a function's start always stays in place)
              are the table's TARGET entries, so the runtime can see whether its rewrites kept them in place;
  one write   how the runtime will change it: one aligned unit, or the gate (then the site's first two bytes lie in
              one cache line).
Exit code 1 when a site fails.
"""
import sys
import tempfile
from pathlib import Path

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from capstone import x86_const as x86

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import cheats  # noqa: E402

EXECUTABLES = ('eboot.bin', 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf')
DECODER = Cs(CS_ARCH_X86, CS_MODE_64)
DECODER.detail = True


def decode(data, address):
    """([(offset, length, mnemonic, jump target or None, ends the flow)], the offset the instructions end at)."""
    out, at = [], 0
    for ins in DECODER.disasm(data, address):
        target = None
        jump = ins.group(x86.X86_GRP_JUMP)
        if jump and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
            target = ins.operands[0].imm
        ends = ins.id in (x86.X86_INS_JMP, x86.X86_INS_RET, x86.X86_INS_INT3, x86.X86_INS_UD2)
        out.append((ins.address - address, ins.size, f'{ins.mnemonic} {ins.op_str}'.strip(), target, ends))
        at = ins.address - address + ins.size
    return out, at


def check_site(kind, name, address, off, on, declared):
    """Problems of one site ([] none) and a description of it."""
    problems = []
    (a, a_end), (b, b_end) = decode(off, address), decode(on, address)
    changed = [i for i in range(len(off)) if off[i] != on[i]]
    if a_end != b_end or a_end <= changed[-1] or off[a_end:] != on[a_end:]:
        return [f'the forms do not decode to one boundary past the changed bytes (off +{a_end}, on +{b_end})'], ''
    low, high = changed[0], changed[-1] + 1
    # The changed span: the instructions of either form that hold a changed byte.
    for form in (a, b):
        for start, size, *_rest in form:
            if start < high and start + size > low:
                low, high = min(low, start), max(high, start + size)
    for label, form in (('off', a), ('on', b)):
        starts = {start for start, *_rest in form} | {a_end}
        if low not in starts or high not in starts:
            problems.append(f'the changed bytes {low}..{high} do not start and end at an instruction of the {label} form')
    inside_off = [start for start, *_rest in a if low < start < high]
    if inside_off:
        problems.append(f'the original code has an instruction boundary inside the changed bytes (+{inside_off[0]}): a '
                        'thread can stand there')
    reached = True
    for start, size, text, _target, ends in b:
        if low < start < high and reached:
            problems.append(f'the on form runs into +{start} ({text}): a thread can stand there when it goes off')
        if start >= low:
            reached = reached and not ends
    jumps = set()
    for form in (a, b):
        for start, size, text, target, _ends in form:
            if target is not None and not text.startswith('call') and start < high and start + size > low \
                    and not address + low <= target <= address + high:
                jumps.add(target)
    if jumps != set(declared):
        problems.append('jump targets ' + ', '.join(f'{t:#x}' for t in sorted(jumps)) + ' but the table has ' +
                        (', '.join(f'{t:#x}' for t in sorted(declared)) or 'none'))
    first, last = address + changed[0], address + changed[-1]
    unit = next((size for size in (1, 2, 4, 8) if first // size == last // size), 0)
    if not unit and (len(off) < 2 or address % 64 == 63):
        problems.append('neither one aligned unit nor a gate in one cache line')
    how = f'one {unit}-byte write' if unit else 'gate'
    text = (f'{kind} {name} {address:#x}: ' + '; '.join(t for _s, _z, t, _t, _e in a if True)[:60] + '  ->  ' +
            '; '.join(t for _s, _z, t, _t, _e in b)[:60] + f'  [{how}]')
    return problems, text


def check(folder):
    failed = 0
    for exe in EXECUTABLES:
        path = Path(folder) / exe
        if not path.is_file():
            print(f'{path}: not there, skipped')
            continue
        data = path.read_bytes()
        with tempfile.TemporaryDirectory() as out:
            lines = cheats.table_lines(data, [], out)
        if lines is None:
            print(f'{path}: not a supported version')
            failed += 1
            continue
        print(f'{path} ({cheats.code_hash(data)[:8]}):')
        for line in lines:
            kind, name, *rest = line.split()
            if kind not in ('code', 'detour'):
                continue
            address, off, on = int(rest[0], 16), bytes.fromhex(rest[1]), bytes.fromhex(rest[2])
            declared = [int(item.split(':')[0], 16) for item in rest[4 if kind == 'detour' else 3:]]
            if kind == 'detour':
                # on: jmp to the thunk (outside the image: no target of the site's own); the thunk's code jumps on to
                # the declared target
                code = bytes.fromhex(rest[3])
                problems, text = check_site(kind, name, address, off, on, [])
                if decode(code, 0)[1] != len(code):
                    problems.append('the thunk\'s code does not decode')
                if len(declared) != 1:
                    problems.append('a detour has one target')
                # (the jump's distance is the runtime's: e9 00000000 here decodes as a jump to the next instruction)
            else:
                problems, text = check_site(kind, name, address, off, on, declared)
            print(f'  {"ok  " if not problems else "FAIL"} {text}')
            for problem in problems:
                print(f'       {problem}')
            failed += bool(problems)
    return failed


def main():
    folders = sys.argv[1:]
    if not folders:
        print(__doc__)
        return 2
    failed = sum(check(folder) for folder in folders)
    print('all sites can be switched while the game runs' if not failed else f'{failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
