"""scripts/game_languages.py: a copy's languages from the game's files (run: python3 -m unittest tests/test_game_languages.py).

The synthetic image has the pieces the reader looks for, laid out as no real build has them (other addresses, another
base register): the reader finds everything by structure. BB_TEST_GAMES=<folder with the dumps> also checks real copies
(folders named like 'EU CUSA02343 v1.02')."""
import os
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import game_languages as G  # noqa: E402

NAMES = ['ENGLISH', 'FRENCH', 'ITALIAN', 'GERMAN', 'SPANISH', 'DANISH', 'PORTUGUESE', 'DUTCH', 'JAPANESE', 'KOREAN',
         'FINNISH', 'NORWEGIAN', 'SWEDISH', 'CHINESE', 'RUSSIAN', 'POLISH', 'SAM_SPANISH', 'BRAZILIAN', 'GREEK',
         'CZECH', 'TURKISH']
SYSTEMS = [1, 2, 5, 4, 3, 14, 7, 6, 0, 9, 12, 15, 13, 10, 8, 16, 20, 17, 1, 1, 19]
FOLDERS = {'ENGLISH': 'english', 'FRENCH': 'french', 'ITALIAN': 'italian', 'GERMAN': 'german', 'SPANISH': 'spanish',
           'PORTUGUESE': 'portuguese', 'DUTCH': 'dutch', 'JAPANESE': 'japanese', 'RUSSIAN': 'russian',
           'POLISH': 'polish', 'SAM_SPANISH': 'sam-spanish', 'BRAZILIAN': 'brazilian', 'TURKISH': 'turkish'}
EU_TEXT, US_TEXT = 0x1cdcff, 0x30003
EU_ROWS = [0, 1, 2, 3, 4, 5, 6, 7, 10, 11, 12, 14, 15, 18, 19, 20]


def synthetic(base=6, titles=(('CUSA09001', EU_TEXT, 0xc1caf), ('CUSA09002', US_TEXT, US_TEXT)), pairs=(3, 19),
              with_code=True):
    """An image: code at 0x1000 (the set-up's stores, base register `base`), strings at 0x4000, the title table at
    0x6000 with its relocations."""
    data = bytearray(0x8000)
    at = 0x4000
    data[at - 5:at] = b'\x80?\x00 A'          # data right before the first folder name, no NUL (as 1.00 has it)
    first_name = None
    for name in NAMES:
        if name in FOLDERS:
            folder = FOLDERS[name].encode() + b'\0'
            data[at:at + len(folder)] = folder
            at += len(folder)
        text = b'LANGUAGE_' + name.encode() + b'\0'
        data[at:at + len(text)] = text
        if first_name is None:
            first_name = at + 9
        at += len(text)
        code3 = name[:3].lower().encode() + b'\0'
        data[at:at + 4] = code3
        at += 4
    data[at:at + 8] = b'No lang\0'
    code = bytearray()
    lea_at = 0x1000
    code += b'\x48\x8d\x05' + struct.pack('<i', first_name - (lea_at + 7))      # lea rax, [rip+name]
    code += b'\x48\x89' + bytes([0x40 | base]) + b'\x30'                          # mov [base+0x30], rax
    for i in range(G.RECORDS):
        ident, system = 8 + 0x38 * i, 0x18 + 0x38 * i

        def store(disp, value):
            if disp < 0x80:
                return b'\xc7' + bytes([0x40 | base, disp]) + struct.pack('<I', value)
            return b'\xc7' + bytes([0x80 | base]) + struct.pack('<II', disp, value)
        code += store(ident, i) + store(ident + 4, 1) + store(ident + 8, 0x93da30bb + i)
        if i in pairs:   # movabs rcx, (system << 32 | n) ; mov [base+system-4], rcx
            code += b'\x48\xb9' + struct.pack('<Q', SYSTEMS[i] << 32 | (i + 2))
            code += b'\x48\x89' + bytes([0x80 | 1 << 3 | base]) + struct.pack('<I', system - 4)
        else:
            code += store(system, SYSTEMS[i])
    if with_code:
        data[0x1000:0x1000 + len(code)] = code
    image = G.Image.__new__(G.Image)
    image.data, image.size, image.code_end, image.relative = data, len(data), 0x3000, {}
    strings = 0x5000
    for n, (title, text, audio) in enumerate(titles):
        data[strings:strings + 10] = title.encode() + b'\0'
        entry = 0x6000 + 0x20 * n
        image.relative[entry] = strings
        struct.pack_into('<II', data, entry + 0x14, text, audio)
        strings += 10
    data[0x5000 - 1] = 0
    return image, first_name


class ReaderTests(unittest.TestCase):
    def test_names_in_the_games_order_with_their_speech_folders(self):
        image, first = synthetic()
        names = G.language_names(image)
        self.assertEqual([n[0] for n in names], NAMES)
        self.assertEqual([n[1] for n in names], [FOLDERS.get(n) for n in NAMES])
        self.assertEqual(names[0][2], first)

    def test_system_languages_from_the_set_up_in_both_code_shapes(self):
        for base in (3, 7, 6):          # rbx (1.02), rdi (1.00), rsi (neither)
            image, first = synthetic(base=base)
            self.assertEqual(G.record_constants(image, first), dict(enumerate(SYSTEMS)), base)
        image, first = synthetic(pairs=())
        self.assertEqual(G.record_constants(image, first), dict(enumerate(SYSTEMS)))

    def test_no_set_up_found_gives_nothing(self):
        image, first = synthetic(with_code=False)
        self.assertEqual(G.record_constants(image, first), {})

    def test_title_table_by_strings_and_relocations(self):
        image, _ = synthetic()
        self.assertEqual(G.title_masks(image), {'CUSA09001': (EU_TEXT, 0xc1caf), 'CUSA09002': (US_TEXT, US_TEXT)})

    def test_system_ids_follow_the_games_rule(self):
        first = {}
        for i, name in enumerate(NAMES):
            first.setdefault(SYSTEMS[i], name)
        self.assertEqual(G.system_ids('ENGLISH', 1, first), [1, 18])
        self.assertEqual(G.system_ids('FRENCH', 2, first), [2, 22])
        self.assertEqual(G.system_ids('CHINESE', 10, first), [10, 11])
        self.assertEqual(G.system_ids('GREEK', 1, first), [])     # the game gives Greek 1: English has it first
        self.assertEqual(G.system_ids('CZECH', 1, first), [])

    def test_a_folder_without_an_executable_lists_its_speech_folders(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            speech = Path(tmp) / 'u3data/build/main/sound1/streams/speech'
            speech.mkdir(parents=True)
            for name in ('english', 'german'):
                (speech / f'{name}_ps4.psarc').write_bytes(b'')
            result = G.read(tmp)
            self.assertEqual(result['level'], 'files')
            self.assertEqual([(r['name'], r['row'], r['system']) for r in result['rows']],
                             [('ENGLISH', None, [1, 18]), ('GERMAN', None, [4])])
            self.assertIsNone(G.row_for_system(result, 1))   # no row order: nothing to answer the game's list with


GAMES = os.environ.get('BB_TEST_GAMES')


@unittest.skipUnless(GAMES and Path(GAMES).is_dir(), 'BB_TEST_GAMES is not set')
class RealCopies(unittest.TestCase):
    def check(self, folder, ids, first_start, speech, picks):
        path = Path(GAMES) / folder
        if not path.is_dir():
            self.skipTest(f'{folder} is not there')
        result = G.read(path)
        self.assertEqual(result['level'], 'table', result['notes'])
        self.assertEqual(result['system_source'], "the language manager's set-up")
        self.assertEqual(result['notes'], [])
        self.assertEqual([r['id'] for r in result['rows']], ids)
        self.assertEqual([r['row'] for r in result['rows']], list(range(len(ids))))
        self.assertEqual(result['first_start_list'], first_start)
        self.assertEqual(sorted(r['name'] for r in result['rows'] if r['speech']), sorted(speech))
        for system, name in picks.items():
            row = G.row_for_system(result, system)
            self.assertEqual(row and row['name'], name, system)

    EU_PICKS = {1: 'ENGLISH', 18: 'ENGLISH', 2: 'FRENCH', 22: 'FRENCH', 4: 'GERMAN', 5: 'ITALIAN', 3: 'SPANISH',
                6: 'DUTCH', 7: 'PORTUGUESE', 8: 'RUSSIAN', 16: 'POLISH', 19: 'TURKISH', 12: 'FINNISH', 13: 'SWEDISH',
                14: 'DANISH', 15: 'NORWEGIAN', 0: None, 9: None, 10: None, 11: None, 17: None, 20: None, 21: None}
    US_PICKS = {1: 'ENGLISH', 18: 'ENGLISH', 2: 'FRENCH', 22: 'FRENCH', 20: 'SAM_SPANISH', 17: 'BRAZILIAN',
                4: None, 3: None, 7: None, 8: None, 0: None}

    def test_eu(self):
        for version in ('1.00', '1.02'):
            self.check(f'EU CUSA02343 v{version}', EU_ROWS, True, ['ENGLISH', 'FRENCH', 'ITALIAN', 'GERMAN', 'DUTCH'],
                       self.EU_PICKS)

    def test_us(self):
        for version in ('1.00', '1.02'):
            self.check(f'US CUSA02320 v{version}', [0, 1, 16, 17], False,
                       ['ENGLISH', 'FRENCH', 'SAM_SPANISH', 'BRAZILIAN'], self.US_PICKS)

    def test_ru(self):
        self.check('RU CUSA02344 v1.02', EU_ROWS, True, ['ENGLISH', 'RUSSIAN', 'POLISH', 'TURKISH'], self.EU_PICKS)

    def test_es(self):
        self.check('ES CUSA02826 v1.02', EU_ROWS, True, ['ENGLISH', 'FRENCH', 'SPANISH', 'PORTUGUESE'], self.EU_PICKS)

    def test_a_title_the_table_does_not_have_gets_every_language(self):
        path = Path(GAMES) / 'EU CUSA02343 v1.02'
        if not path.is_dir():
            self.skipTest('not there')
        from unittest.mock import patch
        with patch.object(G, 'title_id', return_value='CUSA99999'):
            result = G.read(path)
        self.assertEqual(len(result['rows']), G.RECORDS)
        self.assertTrue(result['first_start_list'])
        self.assertIn('CUSA99999 is not in the game', result['notes'][0])


if __name__ == '__main__':
    unittest.main()
