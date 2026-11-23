#!/usr/bin/env python3
"""The stubs of the cheats' code sites, from scripts/cheats.py's edits (PATCHES, REWARD_PATCHES) and the game files:
writes scripts/cheat_stubs.py (checked in: playing needs no disassembler).

    python tools/make_cheat_stubs.py <game folder> [<game folder> ...]           writes scripts/cheat_stubs.py
    python tools/make_cheat_stubs.py --check <game folder> [<game folder> ...]   exit 1 when it is out of date

A game folder holds eboot.bin, big2-ps4_Shipping.elf and big3-ps4_Shipping.elf; between them the folders must have
all six game codes of cheats.PATCHES (a 1.00 and a 1.02 dump). Needs capstone (pip install capstone).

A cheat's edit is bytes off and on at an address. The runtime does not write it into the game's code: at load it
replaces whole instructions around the edit by a jump to a stub that goes on, through a pointer, to the original
instructions (moved into the stub) or to the edited ones, and switching the cheat writes that pointer
(src/runtime_cheats.c). This tool finds the instructions to replace and writes both pieces of code so that they run
anywhere:
  the site     the instructions that hold a changed byte, and when they are shorter than the jump (5 bytes) the ones
               after them (else before them), as long as no other code jumps into the middle (a sweep over the code
               around) and none of them is a call (its return address would lie in the site);
  moved code   a jump or conditional jump gets a 4-byte distance to its target ([ADDRESS]; to another moved
               instruction: the distance inside the stub), a rip-relative operand a distance to its address
               ([ADDRESS:N]), nops are left out, a conditional jump to the very next instruction too; the code ends
               with a jump back to the first instruction after the site unless it left by a jump of its own;
  a call       that the cheat turns into nops is not moved: the runtime aims it at a stub (kind 'call').
tools/check_cheat_sites.py checks the result against the game files in its own way.
"""
import sys
from pathlib import Path

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from capstone import x86_const as x86

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import cheats  # noqa: E402
import prepare  # noqa: E402

OUTPUT = ROOT / 'scripts' / 'cheat_stubs.py'
EXECUTABLES = ('eboot.bin', 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf')
JUMP_BYTES = 5
SWEEP = 0x10000       # how far around a site other jumps into it are looked for
DECODER = Cs(CS_ARCH_X86, CS_MODE_64)
DECODER.detail = True
ENDS = (x86.X86_INS_JMP, x86.X86_INS_RET, x86.X86_INS_INT3, x86.X86_INS_UD2)
REFUSED = (x86.X86_INS_CALL, x86.X86_INS_RET, x86.X86_INS_INT3, x86.X86_INS_UD2, x86.X86_INS_SYSCALL,
           x86.X86_INS_LOOP, x86.X86_INS_LOOPE, x86.X86_INS_LOOPNE, x86.X86_INS_JRCXZ, x86.X86_INS_JECXZ)


class Image:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        self.code = cheats.code_hash(self.data)
        self.elf, _header, self.headers, _segments, _missing = prepare.parse_self(self.data)

    def at(self, address, size):
        return cheats.image_bytes(self.elf, self.headers, address, size)


def is_nop(ins):
    return ins.id == x86.X86_INS_NOP


def jump_target(ins):
    """The target of a direct jump or conditional jump, else None."""
    if ins.group(x86.X86_GRP_JUMP) and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
        return ins.operands[0].imm
    return None


def jumps_around(image, site):
    """The targets of the direct jumps in the code around `site` and their sources: {target: [source, ...]}. A sweep
    from a start that reaches `site` on an instruction boundary (two starts, in case data lies in between)."""
    found = {}
    sweeps = 0
    for back in range(SWEEP, SWEEP + 64):
        start = max(0, site - back)
        data = image.at(start, site - start + SWEEP)
        if not data:
            continue
        seen, on_boundary, at = {}, False, 0
        while at < len(data):
            ins = next(DECODER.disasm(data[at:at + 16], start + at, 1), None)
            if ins is None:
                at += 1          # data in the code (a jump table, padding): on from the next byte
                continue
            on_boundary = on_boundary or ins.address == site
            target = jump_target(ins)
            if target is not None:
                seen.setdefault(target, []).append(ins.address)
            at += ins.size
        if on_boundary:
            for target, sources in seen.items():
                found.setdefault(target, set()).update(sources)
            sweeps += 1
            if sweeps == 2:
                break
    if not sweeps:
        raise ValueError(f'no sweep of the code reaches {site:#x} on an instruction boundary')
    return found


def choose_site(image, address, original, replacement):
    """(start, end) of the instructions to replace for the edit `original` -> `replacement` at `address`."""
    changed = [i for i in range(len(original)) if original[i] != replacement[i]]
    data = image.at(address, len(original) + 32)
    instructions = [(ins.address, ins.address + ins.size, ins.id) for ins in DECODER.disasm(data, address)]
    low, high = address + changed[0], address + changed[-1] + 1
    start = max(a for a, b, _id in instructions if a <= low)
    end = min(b for a, b, _id in instructions if b >= high)
    around = jumps_around(image, address)

    def entered(a, b):   # a jump from outside [a, b) to an instruction inside it (not its first)
        return any(a < target < b and any(not a <= source < b for source in sources)
                   for target, sources in around.items())

    def usable(a, b):
        ids = [i for x, y, i in instructions if a <= x and y <= b]
        return not entered(a, b) and not any(i in REFUSED for i in ids)

    if not usable(start, end):
        raise ValueError(f'the edit at {address:#x} cannot be moved (a jump into it, or a call)')
    while end - start < JUMP_BYTES:
        after = next(((a, b) for a, b, _id in instructions if a == end), None)
        before = next(((a, b) for a, b, _id in instructions if b == start), None)
        if after and usable(start, after[1]):
            end = after[1]
        elif before and usable(before[0], end):
            start = before[0]
        else:
            raise ValueError(f'no room for a jump around the edit at {address:#x}')
    return start, end


def move(code, address, end):
    """`code` (whole instructions at `address`, the site ending at `end`) as code that runs anywhere: the table's
    hex text with [ADDRESS] distances."""
    pieces, label = [], {}      # pieces: (hex, local target or None); label: instruction address -> piece index
    instructions = list(DECODER.disasm(code, address))
    if sum(ins.size for ins in instructions) != len(code):
        raise ValueError(f'the code at {address:#x} does not decode to its end')
    left = False
    for ins in instructions:
        label[ins.address] = None if left else len(pieces)
        if left:
            continue    # behind a jump: never run, and not moved
        raw = bytes(ins.bytes)
        target = jump_target(ins)
        if ins.id in REFUSED:
            raise ValueError(f'{ins.mnemonic} at {ins.address:#x} cannot be moved')
        if is_nop(ins):
            continue
        if target is not None:
            if ins.id == x86.X86_INS_JMP:
                opcode = 'e9'
                left = True
            elif 0x70 <= raw[0] <= 0x7f:
                opcode = f'0f{raw[0] + 0x10:02x}'
            elif raw[0] == 0x0f and 0x80 <= raw[1] <= 0x8f:
                opcode = raw[:2].hex()
            else:
                raise ValueError(f'{ins.mnemonic} at {ins.address:#x}: a form of jump that is not moved')
            if target == ins.address + ins.size and ins.id != x86.X86_INS_JMP:
                continue                                    # a conditional jump to the next instruction: nothing
            if address <= target < end:
                pieces.append((opcode, target))             # to a moved instruction
            else:
                pieces.append((f'{opcode}[{target:x}]', None))
            continue
        relative = [op for op in ins.operands if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP]
        if relative:
            if ins.disp_size != 4:
                raise ValueError(f'{ins.mnemonic} at {ins.address:#x}: a rip-relative operand without a 4-byte distance')
            to = ins.address + ins.size + relative[0].mem.disp
            rest = ins.size - ins.disp_offset - 4
            pieces.append((raw[:ins.disp_offset].hex() + (f'[{to:x}:{rest}]' if rest else f'[{to:x}]') +
                           raw[ins.disp_offset + 4:].hex(), None))
            continue
        pieces.append((raw.hex(), None))
    if not left:
        pieces.append((f'e9[{end:x}]', None))
    label[end] = None

    def piece_size(piece):
        text, local = piece
        return len(text) // 2 + 4 if local is not None else size_of(text)

    def size_of(text):
        total, i = 0, 0
        while i < len(text):
            if text[i] == '[':
                i = text.index(']', i) + 1
                total += 4
            else:
                i += 2
                total += 1
        return total

    starts = [0]
    for piece in pieces:
        starts.append(starts[-1] + piece_size(piece))
    out = ''
    for index, (text, local) in enumerate(pieces):
        if local is None:
            out += text
            continue
        if label.get(local) is None:
            raise ValueError(f'a jump inside the site at {address:#x} goes to {local:#x}, which is not moved')
        distance = starts[label[local]] - starts[index + 1]
        out += text + distance.to_bytes(4, 'little', signed=True).hex()
    return out


def site_entry(image, name, address, original, replacement):
    """(kind, address, original hex, off code, on code) for one edit."""
    original, replacement = bytes.fromhex(original), bytes.fromhex(replacement)
    if image.at(address, len(original)) != original:
        raise ValueError(f'{name}: the game file does not hold the expected bytes at {address:#x}')
    if len(original) == 5 and original[0] == 0xe8 and all(is_nop(i) for i in DECODER.disasm(replacement, address)) \
            and sum(i.size for i in DECODER.disasm(replacement, address)) == 5:
        return 'call', address, original.hex(), '', ''
    start, end = choose_site(image, address, original, replacement)
    off = bytearray(image.at(start, end - start))
    on = bytearray(off)
    for i, value in enumerate(replacement):
        if start <= address + i < end:
            on[address + i - start] = value
        elif value != original[i]:
            raise ValueError(f'{name}: a changed byte of the edit at {address:#x} lies outside its site')
    return 'stub', start, bytes(off).hex(), move(bytes(off), start, end), move(bytes(on), start, end)


def entries(image):
    """{name: [site entry, ...]} for one executable."""
    out = {}
    for name, (address, original, replacement) in cheats.PATCHES[image.code].items():
        out.setdefault(name, []).append(site_entry(image, name, address, original, replacement))
    for _label, address, original, replacement in cheats.REWARD_PATCHES.get(image.code, []):
        out.setdefault('unlock_rewards', []).append(site_entry(image, 'unlock_rewards', address, original, replacement))
    return out


def render(tables):
    names = {code: f"{region}['{exe}']" for region, table in (('EU', cheats.EU), ('US', cheats.US))
             for exe, code in table.items()}
    lines = ['"""The stubs of the cheats\' code sites: generated by tools/make_cheat_stubs.py from scripts/cheats.py\'s edits',
             'and the game files (edit those tables and run the tool; tools/check_cheat_sites.py checks the result).',
             '',
             'game code -> cheat -> [(kind, address, the original instructions, the code off, the code on)]: see cheats.py',
             'for the table the runtime gets. EU: the 1.00 code, US: the 1.02 code (cheats.EU / cheats.US).',
             '"""',
             'STUBS = {']
    for code in sorted(tables, key=lambda c: list(names).index(c)):
        lines.append(f"    '{code}': {{   # {names[code]}")
        for name, sites in tables[code].items():
            lines.append(f"        '{name}': [")
            for kind, address, original, off, on in sites:
                lines.append(f"            ('{kind}', {address:#x}, '{original}',")
                lines.append(f"             '{off}',")
                lines.append(f"             '{on}'),")
            lines.append('        ],')
        lines.append('    },')
    lines.append('}')
    return '\n'.join(lines) + '\n'


def generate(folders):
    tables = {}
    for folder in folders:
        for exe in EXECUTABLES:
            path = Path(folder) / exe
            if not path.is_file():
                continue
            image = Image(path)
            if image.code in cheats.PATCHES and image.code not in tables:
                tables[image.code] = entries(image)
    missing = set(cheats.PATCHES) - set(tables)
    if missing:
        raise ValueError(f'no game file for the game codes {", ".join(sorted(missing))}')
    return render(tables)


def main():
    arguments = sys.argv[1:]
    check = '--check' in arguments
    folders = [a for a in arguments if a != '--check']
    if not folders:
        print(__doc__)
        return 2
    content = generate(folders)
    if check:
        if not OUTPUT.is_file() or OUTPUT.read_text(encoding='utf-8') != content:
            print(f'{OUTPUT.name} is out of date: run tools/make_cheat_stubs.py')
            return 1
        return 0
    OUTPUT.write_text(content, encoding='utf-8', newline='\n')
    print(f'{OUTPUT.name}: {content.count("('stub'")} stubs, {content.count("('call'")} calls')
    return 0


if __name__ == '__main__':
    sys.exit(main())
