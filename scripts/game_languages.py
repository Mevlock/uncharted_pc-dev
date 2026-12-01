#!/usr/bin/env python3
"""The languages a copy of the Uncharted games (The Nathan Drake Collection, or one game on its own) has, read from the
game's files: no game start.

    python scripts/game_languages.py <game folder> [--json]

What is read, and how it is found (nothing by address: the same search works on a release the port has never seen):

1. Uncharted 3's speech folders: u3data/build/main/sound1/streams/speech/<name>_ps4.psarc (when the copy has them:
   a row's 'speech' is then the table's speech language that is also on the disc; else the table's alone).
2. The game's own language table, in its executable (big3-ps4_Shipping.elf, big2-ps4_Shipping.elf or eboot.bin: all
   three programs have the same one; ndlib/text/languagemanager.cpp):
   - the 21 language names in the game's order (its language ids 0..20): the run of "LANGUAGE_<NAME>" strings, each
     with its speech folder name before it and its three-letter code after it;
   - each language's PS4 system language id: the language manager's set-up writes the 21 records with constants
     (record i at +8 + 0x38*i: +0 the id, +0x10 the system language); the set-up is found by its reference to the
     first name and the stores are read from its bytes. Without it (code compiled another way) the names give them.
   - which of them this copy has: the game's table of title ids (CUSA02343 ...), found through its strings and the
     relocations that point at them: +0x14 the text languages (bit i = language i), +0x18 the speech languages.
     A title the table does not have gets every language, as the game itself does then.
   The rows of the game's first-start language list (and of its Language menu) are the copy's text languages in the
   game's order; the game shows the first-start list only when the copy has Greek or Czech text (the European ones).
3. The game's own rule from the PS4 system language to its language: the first language with that system language,
   else French (Canada) 22 -> French, English (United Kingdom) 18 -> English, Chinese (Simplified) 11 -> Chinese.

level: 'table' (1 + 2, the rows in order), or 'files' (only 1: the executable was not readable as expected; the
languages a copy has speech for, no row order - the port does not answer the game's list from that).
"""
import json
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from prepare import parse_self, sfo  # noqa: E402

RECORDS = 21
EXECUTABLES = ('big3-ps4_Shipping.elf', 'big2-ps4_Shipping.elf', 'eboot.bin')
# PS4 system language ids (SCE_SYSTEM_PARAM_LANG_*) by the game's language name: used for the 'files' level and when
# the set-up's constants cannot be read. Greek and Czech have no PS4 id (the game gives them 1).
SYSTEM_BY_NAME = {
    'ENGLISH': 1, 'FRENCH': 2, 'ITALIAN': 5, 'GERMAN': 4, 'SPANISH': 3, 'DANISH': 14, 'PORTUGUESE': 7, 'DUTCH': 6,
    'JAPANESE': 0, 'KOREAN': 9, 'FINNISH': 12, 'NORWEGIAN': 15, 'SWEDISH': 13, 'CHINESE': 10, 'RUSSIAN': 8,
    'POLISH': 16, 'SAM_SPANISH': 20, 'BRAZILIAN': 17, 'GREEK': None, 'CZECH': None, 'TURKISH': 19,
}
# The game's rule for system languages no record has (languagemanager's set-up and its menus).
EXTRA_SYSTEM = {22: 'FRENCH', 18: 'ENGLISH', 11: 'CHINESE'}
SPEECH_FOLDER_NAME = {
    'english': 'ENGLISH', 'french': 'FRENCH', 'italian': 'ITALIAN', 'german': 'GERMAN', 'spanish': 'SPANISH',
    'portuguese': 'PORTUGUESE', 'dutch': 'DUTCH', 'japanese': 'JAPANESE', 'russian': 'RUSSIAN', 'polish': 'POLISH',
    'sam-spanish': 'SAM_SPANISH', 'brazilian': 'BRAZILIAN', 'turkish': 'TURKISH',
}
# English names, as the launcher's Language option has them.
SHOWN = {
    'ENGLISH': 'English', 'FRENCH': 'French', 'ITALIAN': 'Italian', 'GERMAN': 'German', 'SPANISH': 'Spanish',
    'DANISH': 'Danish', 'PORTUGUESE': 'Portuguese', 'DUTCH': 'Dutch', 'JAPANESE': 'Japanese', 'KOREAN': 'Korean',
    'FINNISH': 'Finnish', 'NORWEGIAN': 'Norwegian', 'SWEDISH': 'Swedish', 'CHINESE': 'Chinese (Traditional)',
    'RUSSIAN': 'Russian', 'POLISH': 'Polish', 'SAM_SPANISH': 'Spanish (Latin America)',
    'BRAZILIAN': 'Portuguese (Brazil)', 'GREEK': 'Greek', 'CZECH': 'Czech', 'TURKISH': 'Turkish',
}


class Image:
    """The executable's loaded image (base 0) and its relative relocations (target -> value)."""

    def __init__(self, data):
        elf, _header, ph, _segments, _missing = parse_self(data)
        loads = [p for p in ph if p['type'] in (1, 0x61000010)]
        self.size = max(p['vaddr'] + p['memsz'] for p in loads)
        if self.size > 512 * 1024 * 1024:
            raise ValueError('image too large')
        self.data = bytearray(self.size)
        for p in loads:
            self.data[p['vaddr']:p['vaddr'] + p['filesz']] = elf[p['offset']:p['offset'] + p['filesz']]
        self.code_end = max(p['vaddr'] + p['filesz'] for p in loads if p['flags'] & 1)
        self.relative = {}
        dynamic = next(p for p in ph if p['type'] == 2)
        library = next(p for p in ph if p['type'] == 0x61000000)
        tags = {}
        for pos in range(dynamic['offset'], dynamic['offset'] + dynamic['filesz'], 16):
            tag, value = struct.unpack_from('<QQ', elf, pos)
            if not tag:
                break
            tags.setdefault(tag, value)
        blob = elf[library['offset']:library['offset'] + library['filesz']]
        for at, size in ((0x61000029, 0x6100002d), (0x6100002f, 0x61000031)):  # the jump slots, the relocations
            if at not in tags or size not in tags:
                continue
            table = blob[tags[at]:tags[at] + tags[size]]
            for pos in range(0, len(table) - 23, 24):
                target, info, addend = struct.unpack_from('<QQq', table, pos)
                if info & 0xffffffff == 8:  # R_X86_64_RELATIVE
                    self.relative[target] = addend

    def string(self, at, limit=64):
        end = self.data.find(b'\0', at, at + limit)
        return self.data[at:end].decode('latin1') if end >= 0 else None


def language_names(image):
    """[(name, speech folder or None, vaddr of 'NAME' in 'LANGUAGE_NAME')] in the game's order."""
    start = image.data.find(b'\0LANGUAGE_ENGLISH\0')
    if start < 0:
        raise ValueError('no language names in the executable')
    at = start + 1
    names = []
    # the string before the first name: its speech folder (other data may come right before it, without a NUL)
    tail = re.search(rb'[a-z-]{4,}$', bytes(image.data[max(0, start - 16):start]))
    before = tail.group(0).decode() if tail else None
    while len(names) < 64:
        text = image.string(at)
        if text is None:
            break
        if text.startswith('LANGUAGE_') and re.fullmatch(r'[A-Z_]+', text):
            names.append((text[9:], before, at + 9))
            before = None
        elif re.fullmatch(r'[a-z]{3}', text):
            before = None            # the three-letter code after a name
        elif re.fullmatch(r'[a-z-]{4,}', text):
            before = text            # the next language's speech folder
        else:
            break
        at += len(text) + 1
    if len(names) != RECORDS or names[0][0] != 'ENGLISH':
        raise ValueError(f'{len(names)} language names in the executable, expected {RECORDS}')
    return names


def record_constants(image, first_name_at):
    """{record: system language} from the set-up's stores; {} when the code does not read as expected."""
    data = image.data
    for site in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]', bytes(data[:image.code_end])):
        at = site.start()
        if at + 7 + struct.unpack_from('<i', data, at + 3)[0] != first_name_at:
            continue
        # the store of that name into record 0 (+0x30 of the manager) follows: mov [base+0x30], reg -> the base
        follow = bytes(data[at + 7:at + 7 + 16])
        store = re.search(rb'[\x48\x49\x4c\x4d]\x89[\x40-\x7f]\x30', follow)
        if not store:
            continue
        rex, modrm = follow[store.start()], follow[store.start() + 2]
        base = modrm & 7
        if base == 4 or (rex & 1):   # a SIB byte or r8-r15: not how the known builds have it
            continue
        lo, hi = max(0, at - 0x200), min(image.code_end, at + 0x1400)
        code = bytes(data[lo:hi])
        stores = {}
        # mov dword [base+disp8/32], imm32
        for m in re.finditer(b'\xc7' + bytes([0x40 | base]) + b'(?s:(.)(....))', code):
            stores.setdefault(m.group(1)[0], struct.unpack('<I', m.group(2))[0])
        for m in re.finditer(b'\xc7' + bytes([0x80 | base]) + b'(?s:(....)(....))', code):
            stores.setdefault(struct.unpack('<I', m.group(1))[0], struct.unpack('<I', m.group(2))[0])
        # movabs reg, imm64 ; mov qword [base+disp], reg : two neighbouring dwords in one store
        for m in re.finditer(rb'(?s)\x48([\xb8-\xbf])(........)', code):
            reg = m.group(1)[0] & 7
            value = struct.unpack('<Q', m.group(2))[0]
            tail = code[m.end():m.end() + 24]
            q = re.search(b'\x48\x89' + bytes([0x80 | reg << 3 | base]) + b'(?s:(....))', tail)
            q8 = re.search(b'\x48\x89' + bytes([0x40 | reg << 3 | base]) + b'(?s:(.))', tail)
            disp = struct.unpack('<I', q.group(1))[0] if q else q8.group(1)[0] if q8 else None
            if disp is not None and (value >> 32) < 64 and (value & 0xffffffff) < 64:
                stores.setdefault(disp, value & 0xffffffff)
                stores.setdefault(disp + 4, value >> 32)
        systems = {}
        for i in range(RECORDS):
            ident, system = stores.get(8 + 0x38 * i), stores.get(0x18 + 0x38 * i)
            if ident != i or system is None or system > 63:
                break
            systems[i] = system
        if len(systems) == RECORDS:
            return systems
    return {}


def title_masks(image):
    """{title id: (text mask, speech mask)} from the game's table of title ids."""
    data = image.data
    by_value = {}
    for target, value in image.relative.items():
        by_value.setdefault(value, []).append(target)
    entries = {}
    for m in re.finditer(rb'(?<=\0)(CUSA\d{5})(?=\0)', bytes(data)):
        for target in by_value.get(m.start(), ()):
            entries[target] = m.group(1).decode()
    # the table: entries 0x20 apart; keep the longest such run
    best = []
    for target in sorted(entries):
        run = [target]
        while run[-1] + 0x20 in entries:
            run.append(run[-1] + 0x20)
        if len(run) > len(best):
            best = run
    if len(best) < 2:
        raise ValueError('no table of title ids in the executable')
    return {entries[t]: struct.unpack_from('<II', data, t + 0x14) for t in best}


def speech_folders(game):
    folder = Path(game) / 'u3data/build/main/sound1/streams/speech'
    try:
        return sorted(p.name[:-len('_ps4.psarc')] for p in folder.iterdir() if p.name.endswith('_ps4.psarc'))
    except OSError:
        return []


def title_id(game):
    try:
        return sfo((Path(game) / 'sce_sys/param.sfo').read_bytes()).get('TITLE_ID')
    except (OSError, ValueError, struct.error):
        match = re.search(r'CUSA\d{5}', Path(game).name)
        return match.group(0) if match else None


def system_ids(name, system, first_of_system):
    """The PS4 system languages the game maps to this language (its record's own first, then the rule's extras)."""
    ids = []
    if system is not None and first_of_system.get(system) == name:
        ids.append(system)
    ids += [extra for extra, target in sorted(EXTRA_SYSTEM.items()) if target == name and extra not in first_of_system]
    return ids


def read(game):
    """The copy's languages: dict(level, title_id, rows, speech, first_start_list, notes)."""
    game = Path(game)
    title = title_id(game)
    speech = speech_folders(game)
    notes = []
    result = dict(title_id=title, executable=None, speech_folders=speech, notes=notes)
    try:
        # the three programs carry the same language records and the same collection entries of the title table (a
        # game sold on its own has only its own program, with its own title ids): the first one there is read
        executable = next((name for name in EXECUTABLES if (game / name).is_file()), None)
        if executable is None:
            raise ValueError('no game executable in the folder')
        result['executable'] = executable
        image = Image((game / executable).read_bytes())
        names = language_names(image)
        systems = record_constants(image, names[0][2])
        if systems:
            source = "the language manager's set-up"
        else:
            source = 'the language names'
            systems = {i: (SYSTEM_BY_NAME.get(n[0]) if SYSTEM_BY_NAME.get(n[0]) is not None else 1)
                       for i, n in enumerate(names)}
            notes.append("the set-up's constants were not readable: PS4 ids from the language names")
        masks = title_masks(image)
        if title in masks:
            text, audio = masks[title]
        else:
            text = audio = 0xffffffff
            notes.append(f'{title} is not in the game\'s table of title ids ({", ".join(sorted(masks))}): '
                         'the game gives such a copy every language')
    except (OSError, ValueError, struct.error, StopIteration, KeyError) as error:
        notes.append(f'executable not readable as expected ({error}): speech folders only, no row order')
        first = {}
        rows = []
        for folder in speech:
            name = SPEECH_FOLDER_NAME.get(folder)
            if name:
                rows.append(dict(row=None, id=None, name=name, shown=SHOWN[name],
                                 system=[SYSTEM_BY_NAME[name]] + [e for e, t in sorted(EXTRA_SYSTEM.items())
                                                                  if t == name],
                                 speech=True))
        result.update(level='files', rows=rows, first_start_list=None, system_source=None)
        return result
    first_of_system = {}
    for i in range(RECORDS):
        first_of_system.setdefault(systems[i], names[i][0])
    rows = []
    for i, (name, folder, _at) in enumerate(names):
        if not text >> i & 1:
            continue
        has_speech = bool(audio >> i & 1) and folder is not None
        if has_speech and speech and folder not in speech:
            notes.append(f'{name}: the game\'s table gives this copy {folder} speech, but its folder is missing')
        rows.append(dict(row=len(rows), id=i, name=name, shown=SHOWN.get(name, name.title()),
                         system=system_ids(name, systems[i], first_of_system), speech=has_speech and (not speech or folder in speech)))
    listed = {names[i][1] for i in range(RECORDS) if audio >> i & 1 and text >> i & 1 and names[i][1]}
    for folder in speech:
        if folder not in listed:
            notes.append(f'speech folder {folder} is not a speech language of this copy in the game\'s table')
    ids = [r['id'] for r in rows]
    result.update(level='table', rows=rows, system_source=source,
                  first_start_list=any(names[i][0] in ('GREEK', 'CZECH') for i in ids))
    return result


def row_for_system(result, system):
    """The row the game's own rule gives a PS4 system language in this copy; None: no row (or no row order)."""
    for row in result['rows']:
        if system in row['system'] and row['row'] is not None:
            return row
    return None


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    result = read(argv[1])
    if '--json' in argv:
        print(json.dumps(result, indent=1))
        return 0
    print(f"{result['title_id']} ({result['executable']}): level {result['level']}"
          + (f", PS4 ids from {result['system_source']}" if result.get('system_source') else '')
          + (f"; first-start language list: {'yes' if result['first_start_list'] else 'no (the game never asks)'}"
             if result['first_start_list'] is not None else ''))
    for row in result['rows']:
        print(f"  row {row['row']}: game id {row['id']} {row['name']} ({row['shown']}), PS4 {row['system']}"
              f"{', speech' if row['speech'] else ''}")
    print('  speech folders:', ' '.join(result['speech_folders']) or 'none')
    for note in result['notes']:
        print('  note:', note)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
