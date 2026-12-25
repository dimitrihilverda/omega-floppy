#!/usr/bin/env python3
"""Makes an .m3u playlist for every game of more than one disk, so TheA1200's carousel starts it with one press.

  python make_playlists.py N:\\Games            shows what it would do
  python make_playlists.py N:\\Games --write    does it

For disks named "Game-1.adf", "Game-2.adf" or "Game (Disk 1 of 2).adf", in one folder or a folder per game.
It only adds files: nothing is overwritten, renamed or removed.
"""
import argparse, collections, os, re, sys

NAMES = [re.compile(r'(?P<game>.+?)\s*\(Dis[kc] (?P<n>\d+) of \d+\)(?P<rest>.*)\.adf', re.I),
         re.compile(r'(?P<game>.+)-(?P<n>\d+)(?P<rest>)\.adf', re.I)]


def playlists(files):
    """{name of the playlist: disks in order}, for the games whose disks are all there."""
    games = collections.defaultdict(list)
    for f in files:
        m = next(filter(None, (r.fullmatch(f) for r in NAMES)), None)
        if m: games[m['game'] + m['rest']].append((int(m['n']), f))
    return {g + '.m3u': [f for _, f in sorted(d)] for g, d in games.items()
            if len(d) > 1 and sorted(n for n, _ in d) == list(range(1, len(d) + 1))}


def main():
    sys.stdout.reconfigure(errors='replace')
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('folder'); a.add_argument('--write', action='store_true')
    a = a.parse_args()
    if not os.path.isdir(a.folder): sys.exit(f'no such folder: {a.folder}')
    new = there = 0
    for folder, dirs, files in os.walk(a.folder):
        dirs[:] = sorted(d for d in dirs if d.upper() != 'THEA1200' and d[0] not in '.@#')
        for name, disks in sorted(playlists(files).items()):
            if name in files: there += 1; continue
            print(os.path.join(os.path.relpath(folder, a.folder), name), f'({len(disks)} disks)')
            if a.write:
                with open(os.path.join(folder, name), 'x', encoding='utf-8', newline='\n') as f: f.write('\n'.join(disks) + '\n')
            new += 1
    print(f'{new} playlists {"made" if a.write else "to make (add --write)"}, {there} already there')


if __name__ == '__main__': main()
