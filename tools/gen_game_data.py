"""Erzeugt src/game_data.h aus opentracks Spieleliste ("facetracknoir supported games.csv").

Aufruf:  python -I tools/gen_game_data.py <pfad zur csv> src/game_data.h
Schlüssel wie in opentrack csv/csv.cpp: nur Zeilen "V170" mit 22 Hex-Zeichen haben einen Schlüssel.
"""
import sys, io

def table_from(code):
    h = [code[i:i + 2] for i in range(0, 22, 2)]  # 11 Bytes
    # opentrack-scanf-Reihenfolge: fuzz2, fuzz0, t3, t2, t1, t0, t7, t6, t5, t4, fuzz1
    t = [0] * 8
    t[3], t[2], t[1], t[0] = (int(h[2], 16), int(h[3], 16), int(h[4], 16), int(h[5], 16))
    t[7], t[6], t[5], t[4] = (int(h[6], 16), int(h[7], 16), int(h[8], 16), int(h[9], 16))
    return t

def cstr(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'

src, dst = sys.argv[1], sys.argv[2]
games = {}
for n, line in enumerate(io.open(src, encoding='latin-1')):
    if n == 0:
        continue
    cols = line.rstrip('\r\n').split(';')
    if len(cols) != 8:
        continue
    name, since, gid, code = cols[1].strip(), cols[3].strip(), cols[6].strip(), cols[7].strip()
    try:
        gid = int(gid)
    except ValueError:
        continue
    if not (0 < gid < 65536):
        continue
    key = table_from(code) if since != 'V160' and len(code) == 22 else None
    if key is not None and not any(key):
        key = None
    if gid in games and games[gid][1] is not None and key is None:
        continue  # vorhandenen Eintrag mit Schlüssel behalten
    if gid in games and key is None:
        continue
    games[gid] = (name, key)

# DCS World meldet sich mit 1003 (in der Liste noch "Black Shark")
NAMES = {1003: 'DCS World', 1006: 'DCS'}
for gid, nm in NAMES.items():
    if gid in games:
        games[gid] = (nm, games[gid][1])

out = io.open(dst, 'w', encoding='utf-8', newline='\n')
out.write('#pragma once\n')
out.write('// Erzeugt von tools/gen_game_data.py aus opentracks Spieleliste\n')
out.write('// ("settings/facetracknoir supported games.csv", https://github.com/opentrack/opentrack, ISC-Lizenz).\n')
out.write('// TrackIR-Spiele-ID, Name und (falls das Spiel Verschlüsselung will) der 8-Byte-Schlüssel.\n\n')
out.write('#include <cstdint>\n\n')
out.write('struct GameInfo {\n    uint16_t id;\n    bool hasKey;\n    uint8_t key[8];\n    const char* name;\n};\n\n')
out.write('inline constexpr GameInfo kGames[] = {\n')
for gid in sorted(games):
    name, key = games[gid]
    k = key or [0] * 8
    out.write('    {%d, %s, {%s}, %s},\n' % (gid, 'true' if key else 'false', ', '.join('0x%02X' % b for b in k), cstr(name)))
out.write('};\n\n')
out.write('inline const GameInfo* FindGame(int id) {\n    for (const GameInfo& g : kGames)\n        if (g.id == id) return &g;\n    return nullptr;\n}\n')
out.close()
print(len(games), 'Spiele,', sum(1 for g in games.values() if g[1]), 'mit Schluessel')
