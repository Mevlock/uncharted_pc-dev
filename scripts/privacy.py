# SPDX-License-Identifier: GPL-2.0-or-later
"""The Windows user name and the home folder taken out of text a player may post (last_run.log, the report zip).

The same rules as launcher-cs/Logic/Privacy.cs (keep both in step): the home folder (also its 8.3 short form, either
slash, doubled backslashes as in JSON, any case) becomes %USERPROFILE% ($HOME elsewhere), the user name or the PC's
name as a folder of its own elsewhere ("D:\\bob\\Games", "\\\\BOBS-PC\\share") becomes <user> / <pc>. A name only
replaces whole folder names: "bob" leaves "C:\\Users\\bobby" and "bob's" alone, and a generic account name ("user",
"admin") is left as it is. Used by run.py (the game's output) and the Python launcher (the log header)."""
import os
import re
import sys

# Not names of a person: the port's own "user" folder and Windows' built-in accounts and folders.
GENERIC = {'user', 'users', 'admin', 'administrator', 'public', 'default', 'guest', 'owner', 'windows', 'system',
           'root', 'home'}
# (a match ends where a folder name would: not before a letter, digit, "_" or "-", nor before ".x")
END = r'(?![\w\-])(?!\.\w)'


def _path_pattern(path):
    """A path as a pattern: each separator matches \\, / or \\\\ (JSON); the rest literally."""
    return r'[\\/]{1,2}'.join(re.escape(part) for part in re.split(r'[\\/]+', path))


def _name_pattern(name, before):
    if not name or not name.strip() or len(name) < 2 or name.lower() in GENERIC:
        return None
    return re.compile(before + re.escape(name) + END, re.IGNORECASE)


class Privacy:
    def __init__(self, homes, user_name, machine_name, home_placeholder):
        self.home_text = home_placeholder
        forms, seen = [], set()
        for home in homes:
            if not home or not home.strip():
                continue
            home = home.rstrip('\\/')
            # (a drive root or "/" is no home folder to take out)
            if len([s for s in re.split(r'[\\/]', home) if s]) < 2 or home.lower() in seen:
                continue
            seen.add(home.lower())
            forms.append(home)
        forms.sort(key=len, reverse=True)
        self.home = (re.compile('(?:' + '|'.join(map(_path_pattern, forms)) + ')' + END, re.IGNORECASE)
                     if forms else None)
        self.user = _name_pattern(user_name, r'(?<=[\\/])')
        self.machine = _name_pattern(machine_name, r'(?<=[\\/]{2})')

    def anonymise(self, text):
        if not text:
            return text
        if self.home:
            text = self.home.sub(lambda _m: self.home_text, text)
        if self.machine:
            text = self.machine.sub('<pc>', text)
        if self.user:
            text = self.user.sub('<user>', text)
        return text


def short_path(path):
    """The 8.3 form of a path ("C:\\Users\\JOHNSM~1"), or None (none, or not Windows)."""
    if sys.platform != 'win32' or not path:
        return None
    try:
        import ctypes
        buf = ctypes.create_unicode_buffer(1024)
        n = ctypes.windll.kernel32.GetShortPathNameW(str(path), buf, len(buf))
        return buf.value if 0 < n < len(buf) else None
    except (OSError, AttributeError):
        return None


def from_system():
    windows = sys.platform == 'win32'
    homes = [os.path.expanduser('~'), os.environ.get('USERPROFILE' if windows else 'HOME')]
    homes += [short_path(h) for h in list(homes)]
    user = os.environ.get('USERNAME' if windows else 'USER') or ''
    if not user:
        try:
            import getpass
            user = getpass.getuser()
        except (ImportError, KeyError, OSError):
            user = ''
    machine = os.environ.get('COMPUTERNAME', '') if windows else ''
    if not machine:
        try:
            import socket
            machine = socket.gethostname()
        except OSError:
            machine = ''
    return Privacy(homes, user, machine, '%USERPROFILE%' if windows else '$HOME')


_current = None


def clean(text):
    """text with the user name and home folder out (this PC's)."""
    global _current
    if _current is None:
        _current = from_system()
    return _current.anonymise(text)


def clean_bytes(raw):
    """One line of program output as bytes (UTF-8, broken bytes kept as they are), cleaned."""
    text = raw.decode('utf-8', errors='surrogateescape')
    out = clean(text)
    return raw if out == text else out.encode('utf-8', errors='surrogateescape')
