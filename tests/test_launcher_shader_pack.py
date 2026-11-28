"""The launcher's shader preparation status with the one-file shader cache (shaders.pack): this build's prepared marker
(shaders.pack.prepared_<list>, three lines) counts only for this port's pack it names. Temporary folders: no window,
no game."""
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from paths import ROOT


SPEC = importlib.util.spec_from_file_location(
    'uncharted_launcher_shader_pack', ROOT / 'launcher' / 'uncharted_launcher.py')
LAUNCHER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(LAUNCHER)

PACK_LINE = 'pack 0000000000000abc'


def write_pack(folder, pack_id, version=1, port=b'Uncharted PC', magic=b'BBSHPACK', checksum=None):
    """A pack header as gpu/shadps4/video_core/cache_pack.cpp writes it: magic, version, header size, id, time, the
    port's name (16 bytes, zero-padded), 8 reserved, the XXH3-64 of the 56 bytes before it (`checksum`: another)."""
    head = magic + struct.pack('<IIQQ', version, 64, pack_id, 0) + port.ljust(16, b'\0') + bytes(8)
    head += struct.pack('<Q', LAUNCHER.xxh3_64_short(head) if checksum is None else checksum)
    assert len(head) == 64
    (folder / 'shaders.pack').write_bytes(head)


class ShaderPackTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.folder = root / 'cache' / 'CUSA02320-nan1-perf'
        self.folder.mkdir(parents=True)
        self.list = root / 'u3_variants.txt'
        self.list.write_text('x' * 1234)
        patches = [patch.object(LAUNCHER, 'shader_list', lambda key: (self.list, self.list)),
                   patch.object(LAUNCHER, 'shader_cache_dirs', lambda s, key: [self.folder])]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)

    def tearDown(self):
        self.tmp.cleanup()

    def marker(self, *lines, identity=True, name='shaders.pack.prepared_u3_variants'):
        """A marker file: the given lines, then (identity=True) this port's identity line."""
        lines = list(lines) + ([LAUNCHER.SHADER_MARKER_IDENTITY] if identity else [])
        (self.folder / name).write_text(''.join(line + '\n' for line in lines))

    def stamp(self, size='1234', jitter=''):
        return f'{size}{jitter} cache {LAUNCHER.SHADER_CACHE_VERSIONS}'

    def test_pack_id_read_from_header(self):
        write_pack(self.folder, 0x0123456789ABCDEF)
        self.assertEqual(LAUNCHER.shader_pack_id(self.folder), '0123456789abcdef')

    def test_other_format_or_no_pack_has_no_id(self):
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))
        write_pack(self.folder, 5, version=2)
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))
        (self.folder / 'shaders.pack').write_bytes(b'BBSH')
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))

    def test_pack_with_a_damaged_header_has_no_id(self):
        # The game gives such a pack a new id (cache_pack.cpp, Open): its markers no longer count.
        write_pack(self.folder, 0xABC, checksum=12345)
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))

    def test_checksum_of_a_header_the_game_wrote(self):
        # The header of a test build's shaders.pack (2026-11-27): XXH3-64 of its first 56 bytes, the last 8.
        head = bytes.fromhex('424253485041434b01000000400000007bc70eecdcc28865fa4b076b00000000'
                             '556e63686172746564205043000000000000000000000000e52d9cf22c7a3b9a')
        self.assertEqual(LAUNCHER.xxh3_64_short(head[:56]), int.from_bytes(head[56:], 'little'))
        (self.folder / 'shaders.pack').write_bytes(head)
        self.assertEqual(LAUNCHER.shader_pack_id(self.folder), '6588c2dcec0ec77b')

    @unittest.skipUnless(LAUNCHER.os.name == 'nt', 'Windows share modes')
    def test_game_opens_the_pack_while_the_launcher_reads_it(self):
        # The game's open of the pack (cache_pack.cpp OpenNative: read, write and delete access, every share mode)
        # while the launcher's read handle is open: it must succeed (with Python's open() it failed: no delete
        # sharing).
        import ctypes
        from ctypes import wintypes
        kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel32.CreateFileW.restype = wintypes.HANDLE
        kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                         wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        pack = self.folder / 'shaders.pack'

        def game_open():
            handle = kernel32.CreateFileW(str(pack), 0x80000000 | 0x40000000 | 0x10000, 7, None, 3, 0x80, None)
            if handle in (None, ctypes.c_void_p(-1).value):
                return False
            kernel32.CloseHandle(handle)
            return True
        write_pack(self.folder, 0xABC)
        with open(pack, 'rb'):
            self.assertFalse(game_open())  # the old read: the game's open failed
        with LAUNCHER.open_shared(pack) as f:
            self.assertEqual(len(f.read(64)), 64)
            self.assertTrue(game_open())
        self.assertEqual(LAUNCHER.shader_pack_id(self.folder), '0000000000000abc')

    def test_pack_of_another_port_has_no_id(self):
        write_pack(self.folder, 0xABC, port=b'Some Other Port')
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))
        write_pack(self.folder, 0xABC, magic=b'XXSHPACK')
        self.assertIsNone(LAUNCHER.shader_pack_id(self.folder))

    def test_pack_without_port_name_is_ours(self):
        # Packs of this port's test builds before the name was added (all zero there).
        write_pack(self.folder, 0xABC, port=b'')
        self.assertEqual(LAUNCHER.shader_pack_id(self.folder), '0000000000000abc')

    def test_marker_counts_for_its_pack(self):
        write_pack(self.folder, 0xABC)
        self.marker(self.stamp(), PACK_LINE)
        self.assertTrue(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_with_clip_jitter_words(self):
        write_pack(self.folder, 0xABC)
        self.marker(self.stamp(jitter=' clip-jitter 3'), PACK_LINE)
        self.assertTrue(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_crlf_marker_counts(self):
        write_pack(self.folder, 0xABC)
        text = '\r\n'.join([self.stamp(), PACK_LINE, LAUNCHER.SHADER_MARKER_IDENTITY, ''])
        (self.folder / 'shaders.pack.prepared_u3_variants').write_bytes(text.encode())
        self.assertTrue(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_of_another_pack_does_not_count(self):
        write_pack(self.folder, 0xDEF)  # cleared, or damaged records dropped: a new id
        self.marker(self.stamp(), PACK_LINE)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_of_another_list_does_not_count(self):
        write_pack(self.folder, 0xABC)
        self.marker(self.stamp(size='999'), PACK_LINE)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_of_other_cache_versions_does_not_count(self):
        write_pack(self.folder, 0xABC)
        self.marker('1234 cache 23.16.8', PACK_LINE)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_beside_another_ports_pack_does_not_count(self):
        write_pack(self.folder, 0xABC, port=b'Some Other Port')
        self.marker(self.stamp(), PACK_LINE)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_without_identity_does_not_count(self):
        write_pack(self.folder, 0xABC)
        self.marker(self.stamp(), PACK_LINE, identity=False)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_old_marker_name_does_not_count(self):
        # An earlier build's (or another build's) prepared_<list>, even in the full format: not this build's marker.
        write_pack(self.folder, 0xABC)
        self.marker(self.stamp(), PACK_LINE, name='prepared_u3_variants')
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_folder_cache_of_an_earlier_build_does_not_count(self):
        # 0.3.6.66: one-line marker, profile.bin, no pack: the game's first start decides (moves it when it is
        # obviously this port's and of these versions); the launcher does not count it.
        (self.folder / 'profile.bin').write_bytes(b'p')
        (self.folder / 'tiling_pipelines.txt').write_text('')
        self.marker('1234', identity=False, name='prepared_u3_variants')
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_marker_without_cache_versions_does_not_count(self):
        write_pack(self.folder, 0xABC)
        self.marker('1234', PACK_LINE)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))

    def test_no_marker(self):
        write_pack(self.folder, 0xABC)
        self.assertFalse(LAUNCHER.shaders_prepared({}, 'u3'))


if __name__ == '__main__':
    unittest.main()
