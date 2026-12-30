#!/usr/bin/env python3
"""Puts the shows of an SD card into Videos/Anime as "Title (Year)" with Jellyfin's title, year and cover (poster.jpg).

  JELLYFIN_URL=http://... JELLYFIN_USER=... JELLYFIN_PASS=... tools/jellyfin-covers.py /Volumes/CARD [--into Anime] [--id ...] [--apply]

Seasons in folders of their own ("Show - S02") go into "Title (Year)/Season 02"; a first season alone stays flat.
Season folders of shows on the server get its year ("Season 02 (2023)") and the season's own cover.
Films, and shows with another name on the server: --id "Folder name=TMDB number". Hidden folders are left alone.
Without --apply it only says what it would do. Shows that aren't on the server are looked up through its TMDB search:
check those lines (marked ?) first. Kino's resume positions (resume.txt) follow the folders. Kino must not be running."""
import argparse, glob, json, os, re, shutil, sys, unicodedata, urllib.parse, urllib.request

VIDEO = ('.mkv', '.mp4', '.avi', '.m4v', '.mov', '.webm', '.ts')
AUTH = 'MediaBrowser Client="kino-covers", Device="cli", DeviceId="kino-covers", Version="1"'

def key(s):   # for comparing names: no year, tags, season or quality, no punctuation
    s = re.sub(r'\[[^\]]*\]|\((?:19|20)\d\d\)', ' ', s)
    s = re.sub(r'(?i)\s+(?:-\s*)?(?:S\d+|season \d+|BD|\d{3,4}p)\b', ' ', s)
    s = unicodedata.normalize('NFKD', s).casefold()
    return ' '.join(re.findall(r'\w+', s))

def fat_name(s):   # FAT and exFAT refuse these, and a dot or space at the end
    return re.sub(r'\s+', ' ', re.sub(r'[\\/:*?"<>|]', ' ', s)).strip(' .')

def moved_resume(text, old, new):   # resume.txt ("pos<TAB>duration<TAB>path") after a folder moved
    out = []
    for line in text.splitlines(True):
        f = line.split('\t', 2)
        if len(f) == 3 and f[2].startswith(old + '/'): f[2] = new + f[2][len(old):]
        out.append('\t'.join(f))
    return ''.join(out)

def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('card'); a.add_argument('--into', default='Anime'); a.add_argument('--id', action='append', default=[]); a.add_argument('--apply', action='store_true')
    a = a.parse_args()
    base, token = os.environ['JELLYFIN_URL'].rstrip('/'), ''
    def call(path, data=None):
        h = {'Authorization': AUTH + (f', Token="{token}"' if token else ''), 'Content-Type': 'application/json'}
        r = urllib.request.Request(base + path, None if data is None else json.dumps(data).encode(), h)
        return urllib.request.urlopen(r, timeout=30).read()
    me = json.loads(call('/Users/AuthenticateByName', {'Username': os.environ['JELLYFIN_USER'], 'Pw': os.environ['JELLYFIN_PASS']}))
    token = me['AccessToken']
    known, by_id, ids = {}, {}, dict(i.rsplit('=', 1) for i in a.id)
    for x in json.loads(call(f"/Items?userId={me['User']['Id']}&recursive=true&includeItemTypes=Series,Movie&fields=Path,OriginalTitle,ProviderIds"))['Items']:
        by_id[x['ProviderIds'].get('Tmdb')] = x
        if x['Type'] != 'Series': continue   # films only by number: they often share a show's name
        for n in (x['Name'], x.get('OriginalTitle'), os.path.basename(x.get('Path') or '')):
            if n and key(n): known.setdefault(key(n), x)

    videos = os.path.join(a.card, 'Videos'); into = os.path.join(videos, a.into)
    if not os.path.isdir(videos): sys.exit(f'no Videos folder in {a.card}')
    found, plan, targets = [], [], set()
    for where in (videos, into):
        for d in sorted(os.listdir(where)) if os.path.isdir(where) else []:
            p = os.path.join(where, d)
            if d.startswith('.') or p == into or not os.path.isdir(p): continue
            if where == into and os.path.exists(os.path.join(p, 'poster.jpg')): continue   # done before
            if not any(f.lower().endswith(VIDEO) for _, _, fs in os.walk(p) for f in fs): continue
            if d in ids and ids[d] not in by_id: sys.exit(f'{d}: no {ids[d]} on the server')
            x, sure = by_id[ids[d]] if d in ids else known.get(key(d)), ' '
            if x: name, year, pic = x['Name'], x.get('ProductionYear'), f"/Items/{x['Id']}/Images/Primary?maxWidth=400&quality=90&format=Jpg"
            else:
                hits = json.loads(call('/Items/RemoteSearch/Series', {'SearchInfo': {'Name': key(d)}, 'SearchProviderName': 'TheMovieDb'}))
                if not hits: print(f'- {d}: not found, left alone'); continue
                x, sure = hits[0], '?'; name, year, pic = x['Name'], x.get('ProductionYear'), (x.get('ImageUrl') or '').replace('/original/', '/w500/')
            show = os.path.join(into, unicodedata.normalize('NFC', fat_name(f'{name} ({year})' if year else name)))
            n = re.search(r'(?i)\bS(?:eason )?0*(\d+)$', d)
            found.append((p, show, int(n[1]) if n else 0, pic, sure))
    for p, show, season, pic, sure in found:
        alone = sum(f[1] == show for f in found) == 1
        new = show if season == 0 or (season == 1 and alone) else os.path.join(show, f'Season {season:02}')
        if new.casefold() in targets or (os.path.exists(new) and not os.path.samefile(new, p)):
            print(f'- {os.path.basename(p)}: {os.path.relpath(new, videos)} is already there, left alone'); continue
        targets.add(new.casefold()); plan.append((p, new, show, pic))
        print(f'{sure} {os.path.relpath(p, videos)}  ->  {os.path.relpath(new, videos)}')
    moved = 0
    def move(old, new):   # the resume positions go along at once: a later error must not lose them
        nonlocal moved
        os.makedirs(os.path.dirname(new), exist_ok=True); os.rename(old, new)
        paths = [unicodedata.normalize('NFC', '/mnt/SDCARD/' + os.path.relpath(q, a.card)) for q in (old, new)]
        for r in glob.glob(os.path.join(glob.escape(a.card), '.userdata', '*', 'Kino', 'resume.txt')):
            if not moved: shutil.copy2(r, r + '.bak')
            with open(r, encoding='utf-8', newline='') as f: text = f.read()
            with open(r + '.tmp', 'w', encoding='utf-8', newline='') as f: f.write(moved_resume(text, *paths))
            os.replace(r + '.tmp', r)
        moved += 1
    def cover(folder, pic):
        poster = os.path.join(folder, 'poster.jpg')
        if not pic or os.path.exists(poster): return
        try:
            img = call(pic) if pic.startswith('/') else urllib.request.urlopen(pic, timeout=30).read()
            with open(poster, 'wb') as f: f.write(img)
        except OSError as e: print(f'  no cover for {os.path.relpath(folder, videos)}: {e}')
    for p, new, show, pic in plan if a.apply else []:
        if p != new: move(p, new)
        cover(show, pic)
    seasons = 0
    for d in sorted(os.listdir(into)) if os.path.isdir(into) else []:
        show = os.path.join(into, d); x = known.get(key(d))
        subs = [(q, re.fullmatch(r'Season (\d+)(?: \(\d{4}\))?', q)) for q in sorted(os.listdir(show))] if x and os.path.isdir(show) else []
        subs = [(q, int(m[1])) for q, m in subs if m]
        if not subs: continue
        there = {q.get('IndexNumber'): q for q in json.loads(call(f"/Shows/{x['Id']}/Seasons?userId={me['User']['Id']}"))['Items']}
        for q, n in subs:
            y = there.get(n)
            if not y: print(f'- {d}/{q}: not on the server, left alone'); continue
            year = y.get('ProductionYear') or (y.get('PremiereDate') or '')[:4]
            if not year:   # when its first episode was on
                eps = json.loads(call(f"/Shows/{x['Id']}/Episodes?seasonId={y['Id']}&userId={me['User']['Id']}"))['Items']
                year = min((e['PremiereDate'][:4] for e in eps if e.get('PremiereDate')), default='')
            new = f'Season {n:02} ({year})' if year else q
            own = 'Primary' in y.get('ImageTags', {})
            if q != new and os.path.exists(os.path.join(show, new)): print(f'- {d}/{q}: {new} is already there, left alone'); continue
            print(f"  {d}/{q}  ->  {new}, {'its own cover' if own else 'the cover of the show'}"); seasons += 1
            if not a.apply: continue
            if q != new: move(os.path.join(show, q), os.path.join(show, new))
            cover(os.path.join(show, new), f"/Items/{(y if own else x)['Id']}/Images/Primary?maxWidth=400&quality=90&format=Jpg")
    if not a.apply: print(f'{len(plan)} folders, {seasons} seasons; nothing changed (--apply does it)'); return
    print(f'{len(plan)} folders and {seasons} seasons done, {moved} moved')

if __name__ == '__main__': main()
