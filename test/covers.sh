#!/bin/sh
# tools/jellyfin-covers.py: names compared and written, and resume positions that follow a moved folder.
cd "$(dirname "$0")/.." && python3 -B - <<'P'
import importlib.util
s = importlib.util.spec_from_file_location('covers', 'tools/jellyfin-covers.py'); c = importlib.util.module_from_spec(s); s.loader.exec_module(c)
for n in ('Spy x Family - S02', 'Spy x Family BD', 'SPY x FAMILY (2022) [tmdbid-120089]', '[Group] Spy x Family 1080p'): assert c.key(n) == 'spy x family', (n, c.key(n))
assert c.key('Show 2') != c.key('Show')
assert c.fat_name('\'Tis Time for "Torture," Princess: A/B?') == "'Tis Time for Torture, Princess A B"
t = '-1.0\t0.0\t/V/Show - S01/a\tb.mkv\n5.0\t9.0\t/V/Show - S010/a.mkv\n1.0\t2.0\t/V/Other/x.mkv\n'
t2 = c.moved_resume(t, '/V/Show - S01', '/V/Anime/Show (2024)/Season 01')
assert t2 == t.replace('/V/Show - S01/', '/V/Anime/Show (2024)/Season 01/'), t2
print('covers: ok')
P
