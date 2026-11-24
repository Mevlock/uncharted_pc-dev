#!/usr/bin/env python3
"""Checks the stubs of the cheats' code sites (scripts/cheat_stubs.py) against the game files and against the cheats'
edits (scripts/cheats.py PATCHES, REWARD_PATCHES).

    python tools/check_cheat_sites.py <game folder> [<game folder> ...]

A game folder holds eboot.bin, big2-ps4_Shipping.elf and big3-ps4_Shipping.elf (one per game code: a 1.00 and a 1.02
dump cover all six). Needs capstone (pip install capstone); a developer's tool, not used when playing.

The runtime replaces each site (whole instructions of the game) by a jump to a stub that goes on to one of two pieces
of code: off, the original instructions moved into the stub, or on, the cheat's (src/runtime_cheats.c). Checked here,
apart from tools/make_cheat_stubs.py, which made them:
  the site    the game file holds its bytes; they are whole instructions, at least the 5 bytes of the jump; none is a
              call, a return or a trap; none uses the thread's segment (the runtime rewrites such loads in place) or
              memory below the stack pointer (the red zone pass moves such code itself); no jump from the code around
              goes into the site's middle (a byte scan for jumps, confirmed by a sweep of the instructions);
  off         the stub's code, put at an address of its own, is the original instructions one for one: the same
              bytes, a rip-relative operand at the same address, a jump to the same target (to the moved copy when the
              target is in the site); nops and a conditional jump to the next instruction left out; then a jump to
              the first instruction after the site, unless the code left by a jump;
  on          the same against the site's bytes with the cheat's edit in them;
  a call      (a cheat that drops a call): a call into the game's code, and the edit is nops;
  the edits   every edit of cheats.py has its site, and the table the game gets lists it;
  up to date  scripts/cheat_stubs.py is what tools/make_cheat_stubs.py makes from these game files.
Exit code 1 when anything fails.
"""
import importlib.util
import re
import sys
import tempfile
from pathlib import Path

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from capstone import x86_const as x86

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import cheat_stubs  # noqa: E402
import cheats  # noqa: E402
import prepare  # noqa: E402

EXECUTABLES = ('eboot.bin', 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf')
STUB_AT = 0x40000000          # where the stub's code is put for the comparison (the image at 0)
SCAN = 0x10000
DECODER = Cs(CS_ARCH_X86, CS_MODE_64)
DECODER.detail = True
REFUSED = ('call', 'ret', 'int3', 'ud2', 'syscall', 'loop', 'loope', 'loopne', 'jrcxz', 'jecxz', 'iretq', 'hlt')


def jump_target(ins):
    if ins.group(x86.X86_GRP_JUMP) and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
        return ins.operands[0].imm
    return None


def rip_address(ins):
    """The address of the instruction's rip-relative operand, else None."""
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def assemble(code, at):
    """The table's code as bytes at address `at` (the image at 0)."""
    out = bytearray()
    for part in re.findall(r'\[[0-9a-f]+(?::\d+)?\]|[0-9a-f]{2}', code):
        if part[0] != '[':
            out.append(int(part, 16))
            continue
        address, _colon, rest = part[1:-1].partition(':')
        distance = int(address, 16) - (at + len(out) + 4 + int(rest or 0))
        out += distance.to_bytes(4, 'little', signed=True)
    if ''.join(re.findall(r'\[[0-9a-f]+(?::\d+)?\]|[0-9a-f]{2}', code)) != code:
        raise ValueError('not the table\'s code syntax')
    return bytes(out)


def same_code(form, address, end, code):
    """Problems ([] none) of `code` (a stub's off or on) as a copy of the instructions `form` at `address` (the site
    ends at `end`)."""
    stub = list(DECODER.disasm(assemble(code, STUB_AT), STUB_AT))
    if sum(i.size for i in stub) != len(assemble(code, STUB_AT)):
        return ['the stub\'s code does not decode to its end']
    moved, jumps, problems, at, left = {}, [], [], 0, False
    for ins in DECODER.disasm(form, address):
        if left:
            break
        moved[ins.address] = stub[at].address if at < len(stub) else None
        target = jump_target(ins)
        if ins.id == x86.X86_INS_NOP or (target == ins.address + ins.size and ins.id != x86.X86_INS_JMP):
            continue
        if at == len(stub):
            return [f'the stub ends before {ins.mnemonic} {ins.op_str}']
        copy = stub[at]
        at += 1
        what = f'{ins.mnemonic} {ins.op_str} at {ins.address:#x}'
        if target is not None:
            if copy.mnemonic != ins.mnemonic or jump_target(copy) is None:
                problems.append(f'{what}: the stub has {copy.mnemonic} {copy.op_str}')
            jumps.append((what, target, jump_target(copy)))
            left = ins.id == x86.X86_INS_JMP
        elif rip_address(ins) is not None:
            a, b = bytes(ins.bytes), bytes(copy.bytes)
            d = ins.disp_offset
            if rip_address(copy) != rip_address(ins) or copy.disp_offset != d or a[:d] != b[:d] or a[d + 4:] != b[d + 4:]:
                problems.append(f'{what}: the stub has {copy.mnemonic} {copy.op_str}')
        elif bytes(ins.bytes) != bytes(copy.bytes):
            problems.append(f'{what}: the stub has {copy.mnemonic} {copy.op_str}')
    for what, target, copied in jumps:
        expected = moved.get(target) if address <= target < end else target
        if expected is None or copied != expected:
            problems.append(f'{what}: the stub jumps to {copied:#x}, not {expected if expected is None else hex(expected)}')
    if not left:
        if at == len(stub) or stub[at].id != x86.X86_INS_JMP or jump_target(stub[at]) != end:
            problems.append(f'the stub does not come back to {end:#x}')
        at += 1
    if at != len(stub):
        problems.append('the stub has code the site does not')
    return problems


def jumps_into(image, address, end):
    """Sources of jumps from outside [address, end) to an instruction inside it other than its first: a scan of
    every byte for a jump's encoding, kept when a sweep of the instructions has an instruction there."""
    start = max(0, address - SCAN)
    data = image.at(start, end - start + SCAN) or b''
    candidates = set()
    for i in range(len(data) - 6):
        op, here = data[i], start + i
        if op == 0xe9:
            target = here + 5 + int.from_bytes(data[i + 1:i + 5], 'little', signed=True)
        elif op == 0xeb or 0x70 <= op <= 0x7f or op == 0xe3:
            target = here + 2 + int.from_bytes(data[i + 1:i + 2], 'little', signed=True)
        elif op == 0x0f and 0x80 <= data[i + 1] <= 0x8f:
            target = here + 6 + int.from_bytes(data[i + 2:i + 6], 'little', signed=True)
        else:
            continue
        if address < target < end and not address <= here < end:
            candidates.add(here)
    if not candidates:
        return []
    boundaries, at = set(), 0
    while at < len(data):
        ins = next(DECODER.disasm(data[at:at + 16], start + at, 1), None)
        if ins is None:
            at += 1
            continue
        boundaries.add(ins.address)
        at += ins.size
    if address not in boundaries:
        return sorted(candidates)     # the sweep is out of step here: every candidate counts
    return sorted(candidates & boundaries)


class Image:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        self.code = cheats.code_hash(self.data)
        self.elf, _header, self.headers, _segments, _missing = prepare.parse_self(self.data)

    def at(self, address, size):
        return cheats.image_bytes(self.elf, self.headers, address, size)


def edits(code):
    """[(name, address, original, replacement)] of cheats.py for one game code."""
    out = [(name, address, bytes.fromhex(a), bytes.fromhex(b)) for name, (address, a, b) in cheats.PATCHES[code].items()]
    out += [('unlock_rewards', address, bytes.fromhex(a), bytes.fromhex(b))
            for _label, address, a, b in cheats.REWARD_PATCHES.get(code, [])]
    return out


def check_site(image, name, kind, address, original, off, on, edit):
    problems = []
    end = address + len(original)
    if image.at(address, len(original)) != original:
        return [f'the game file does not hold the site\'s bytes at {address:#x}']
    instructions = list(DECODER.disasm(original, address))
    if sum(i.size for i in instructions) != len(original):
        return ['the site is not whole instructions']
    _name, edit_at, edit_off, edit_on = edit
    changed = [edit_at + i for i in range(len(edit_off)) if edit_off[i] != edit_on[i]]
    if kind == 'call':
        target = instructions[0].operands[0].imm if instructions[0].id == x86.X86_INS_CALL else None
        if len(instructions) != 1 or len(original) != 5 or target is None or not image.at(target, 1):
            problems.append('not one call into the game\'s code')
        if (edit_at, edit_off) != (address, original) or any(i.id != x86.X86_INS_NOP for i in DECODER.disasm(edit_on, address)):
            problems.append('the cheat\'s edit is not this call turned into nops')
        return problems
    if len(original) < 5:
        problems.append('shorter than a jump')
    if not all(address <= c < end for c in changed):
        problems.append('a changed byte of the edit lies outside the site')
    for ins in instructions:
        text = f'{ins.mnemonic} {ins.op_str}'
        if ins.mnemonic in REFUSED:
            problems.append(f'{text}: cannot be moved')
        for op in ins.operands:
            if op.type != x86.X86_OP_MEM:
                continue
            if op.mem.segment in (x86.X86_REG_FS, x86.X86_REG_GS):
                problems.append(f'{text}: uses the thread\'s segment')
            if op.mem.base == x86.X86_REG_RSP and op.mem.disp < 0:
                problems.append(f'{text}: memory below the stack pointer')
    into = jumps_into(image, address, end)
    if into:
        problems.append('jumped into from ' + ', '.join(f'{source:#x}' for source in into))
    edited = bytearray(original)
    for i, value in enumerate(edit_on):
        if address <= edit_at + i < end:
            edited[edit_at + i - address] = value
    try:
        problems += [f'off: {p}' for p in same_code(original, address, end, off)]
        problems += [f'on: {p}' for p in same_code(bytes(edited), address, end, on)]
    except (ValueError, IndexError) as error:
        problems.append(f'the stub\'s code: {error}')
    return problems


def listing(code, at):
    return '; '.join(f'{i.mnemonic} {i.op_str}'.strip() for i in DECODER.disasm(code, at))


def check(folder, seen):
    failed = 0
    for exe in EXECUTABLES:
        path = Path(folder) / exe
        if not path.is_file():
            print(f'{path}: not there, skipped')
            continue
        image = Image(path)
        if image.code not in cheats.PATCHES:
            print(f'{path}: not a supported version')
            failed += 1
            continue
        seen.add(image.code)
        print(f'{path} ({image.code[:8]}):')
        with tempfile.TemporaryDirectory() as out:
            table = cheats.table_lines(image.data, [], out)
        todo = edits(image.code)
        for name, sites in cheat_stubs.STUBS.get(image.code, {}).items():
            for kind, address, original, off, on in sites:
                original = bytes.fromhex(original)
                edit = next((e for e in todo if e[0] == name and address <= e[1] + next(
                    i for i in range(len(e[2])) if e[2][i] != e[3][i]) < address + len(original)), None)
                if edit is None:
                    problems = ['no edit of cheats.py belongs to this site']
                else:
                    todo.remove(edit)
                    problems = check_site(image, name, kind, address, original, off, on, edit)
                line = (f'call {name} {address:x} {original.hex()}' if kind == 'call' else
                        f'stub {name} {address:x} {original.hex()} {off} {on}')
                if line not in table:
                    problems.append('the game\'s table does not list it')
                if kind == 'call':
                    text = f'{listing(original, address)}  ->  aimed at a stub: the function, or a ret'
                else:
                    text = (f'{listing(original, address)}  ->  off: {listing(assemble(off, STUB_AT), STUB_AT)}'
                            f'  |  on: {listing(assemble(on, STUB_AT), STUB_AT)}')
                print(f'  {"ok  " if not problems else "FAIL"} {kind} {name} {address:#x}: {text}')
                for problem in problems:
                    print(f'       {problem}')
                failed += bool(problems)
        for name, address, _a, _b in todo:
            print(f'  FAIL {name}: the edit at {address:#x} has no site in cheat_stubs.py')
            failed += 1
    return failed


def main():
    folders = sys.argv[1:]
    if not folders:
        print(__doc__)
        return 2
    seen = set()
    failed = sum(check(folder, seen) for folder in folders)
    if seen == set(cheats.PATCHES):
        spec = importlib.util.spec_from_file_location('make_cheat_stubs', ROOT / 'tools' / 'make_cheat_stubs.py')
        maker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(maker)
        if maker.generate(folders) != maker.OUTPUT.read_text(encoding='utf-8'):
            print('FAIL scripts/cheat_stubs.py is not what tools/make_cheat_stubs.py makes from these game files')
            failed += 1
    else:
        print('(not all six game codes here: whether scripts/cheat_stubs.py is up to date is not checked)')
    print('all sites are as they should be' if not failed else f'{failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
