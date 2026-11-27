#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the render_sizes / fullscreen_size / fullscreen_resolutions answers of scripts/port_options.py for many
inputs as JSON, for the C# launcher's test (launcher-cs/Tests: its RenderSizes must give the same).

    python tests/make_render_cases.py OUT.json"""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import port_options as po  # noqa: E402

choices = [v for v, _n in po.RENDER_RESOLUTIONS] + ['2560x1440', '1x2', 'bad', '']
outputs = [(1280, 720), (1600, 900), (1920, 1080), (2560, 1080), (2560, 1440), (3440, 1440), (3840, 2160), (5120, 1440),
           (1366, 768), (1680, 1050), (2560, 1600), (3840, 1600), (800, 600), (1920, 1200)]
cases = []
for choice in choices:
    for out in outputs:
        for small in (False, True):
            cases.append({'choice': choice, 'out': list(out), 'small': small,
                          'expect': list(po.render_sizes(choice, out, lambda s=small: s) or [])})
fs = []
for choice in [v for v, _n in po.FULLSCREEN_RESOLUTIONS] + ['junk', '100x100', '']:
    for desktop in [(3440, 1440), (1920, 1080), (2560, 1440), (3840, 2160)]:
        fs.append({'choice': choice, 'desktop': list(desktop), 'expect': list(po.fullscreen_size(choice, desktop))})
modes = [(1280, 720), (1920, 1080), (2560, 1440), (3440, 1440), (2560, 1080), (1600, 900)]
lists = [{'modes': [list(m) for m in mm], 'desktop': list(d) if d else None,
          'expect': [v for v, _n in po.fullscreen_resolutions(mm, d)]}
         for mm in (modes, []) for d in ((3440, 1440), (1920, 1080), (2560, 1440), (3840, 2160), (5120, 1440), (2560, 1600), (1280, 1024))]   # (None would ask this PC)
Path(sys.argv[1]).write_text(json.dumps({'render': cases, 'fullscreen': fs, 'lists': lists}), encoding='utf-8')
print(len(cases), 'render cases,', len(fs), 'fullscreen cases,', len(lists), 'lists')
