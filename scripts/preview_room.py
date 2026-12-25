"""Run python scripts/preview_room.py to regenerate PreviewScene's embedded RO maps and textures."""

from math import cos, exp, hypot, sin
from pathlib import Path
from random import Random
from struct import pack


OUT = Path(__file__).resolve().parents[1] / 'previews/room'
SIZE = 20  # GND; twice as many GAT cells. Spawn (20, 20) is at world (2.5, 0, 2.5).
TILE = 10
# far: a street for ThirdPerson's view distance, wider and much longer (tiles in X and Z). Its spawn, cell (40, 20), is at
# world (2.5, 0, -747.5), looking down +Z.
SIZES = {'far': (40, 170)}
WALL = -50  # Up is negative Y. At yaw 45 the camera looks toward +X, +Z.
BED = 8
WATER = 1.5  # Native water is drawn where the ground lies below (greater Y than) its surface.
TOP = -250  # Spatial tree ceiling: tall props must stay inside every node's bounds.

# Native models from data.grf, placed in front of the spawn. Each entry: model, animation, speed, position, rotation,
# scale. Positions are world units from the room centre; up is negative Y.
# houses: Prontera houses whose painted panes LitWindows lights (prt_h_01/prt_h_02 and the inn's prt_h_22).
# wall: Prontera's clock-tower wall box (30 units) every 28.3 units, so neighbours share coplanar faces.
# torch: standing torches of Prontera, lit by the map effect EF_TORCH as the game's own maps light theirs.
# town: a square of Prontera houses, trees and stalls. dock: a moored ship that rocks on its RSM2 keyframes.
# bay: a beach with a boat afloat (its keel three units under the surface) and seaweed and coral on the bed.
# wood: Prontera's four leafy trees on a meadow. sea: the bottom of the sea, with seaweed and coral.
# cave: a dark hall. Foliage knows both by their names (Foliage_Place).
# far: two clock towers of Al De Baran, 1000 and 1325 units from the spawn, so view distances of 800, 1200 and 1500 show
# none, one and both; trees every 200 units give the scale.
def still(model, x, z, turn=0, size=1, y=0):
    return model, 0, 1, (x, y, z), (0, turn, 0), (size, size, size)


TORCHES = [(18, -12), (-12, 18), (38, 38)]
TORCH_TOP = -18.7
PROPS = {
    'houses': [still('prontera_re\\house_02.rsm', 45, 15),
               still('prontera_re\\house_01.rsm', 15, 55, 90),
               still('prontera_re\\motel_h_01.rsm', 60, 60, 45)],
    'wall': [still('\ud504\ub860\ud14c\ub77c\\\uc2dc\uacc4\ud0d1\ubcbd.rsm', x, 40) for x in (-28.3, 0, 28.3, 56.6)],
    'torch': [still('prontera_re\\torch_01.rsm', x, z) for x, z in TORCHES],
    'town': [still('prontera_re\\house_02.rsm', 62, -22),
                still('prontera_re\\house_01.rsm', -22, 62, 90),
                still('prontera_re\\motel_h_01.rsm', 58, 58, 45),
                still('prontera_re\\trees_01.rsm', 78, 20, 30, 0.8),
                still('prontera_re\\cherrytree_s_01.rsm', 22, 76, 0, 0.8),
                still('prontera_re\\trees_02.rsm', 50, -78, 60, 0.8),
                still('prontera_re\\cherrytree_s_02.rsm', -78, 50, 20, 0.9),
                still('prontera_re\\fruitsstore_01.rsm', 34, 10, 90),
                still('prontera_re\\flowerbasket_01.rsm', 10, 38),
                still('prontera_re\\flowerbasket_06.rsm', 20, 38),
                still('prontera_re\\torch_01.rsm', 16, -16),
                still('prontera_re\\torch_01.rsm', -16, 16)],
    # Rocks at four times its own speed: the game's 15.6 ms steps are then large enough to see without smoothing.
    'dock': [('ilusion\\ship_s_01.rsm2', 2, 4, (14, 0, 58), (0, 45, 0), (-0.32, 0.32, -0.32))],
    'wind': [],
    'cove': [],
    'lamp': [],
    # The three nearest are one model, standing where Trees' Tints (its ShadeAt, by place) gives clearly different shades.
    'wood': [still('prontera_re\\trees_01.rsm', 28, -14, 30, 0.7),
             still('prontera_re\\trees_01.rsm', -14, 41, 60, 0.7),
             still('prontera_re\\trees_01.rsm', 32, 32, 0, 0.8),
             still('prontera_re\\trees_04.rsm', 66, 22, 20, 1),
             still('prontera_re\\trees_01.rsm', 22, 66, 110, 0.7),
             still('prontera_re\\trees_02.rsm', 68, 68, 15, 0.8)],
    'sea': [still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd081.rsm', 30, 4, 0, 0.8),
            still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd082.rsm', 4, 30, 40, 0.8),
            still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd081.rsm', 40, 40, 70, 1),
            still('\ub0b4\ubd80\uc18c\ud488\\\uc0b0\ud63801.rsm', 24, 24, 20, 2)],
    'cave': [],
    'bay': [still('lasagna\\boat_s_01.rsm', 44, 40, 45, 0.45, 4.5),
            still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd081.rsm', 8, 24, 0, 0.32, 5.4),
            still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd082.rsm', 24, 6, 40, 0.32, 3),
            still('\ud574\ubcc0\ub9c8\uc744\\\ud574\ubcc0\uac00_\ud574\ucd081.rsm', 30, 12, 70, 0.32, 4.8),
            still('\ub0b4\ubd80\uc18c\ud488\\\uc0b0\ud63801.rsm', 14, 15, 20, 1.6, 4)],
}
PROPS['far'] = [still('\uc678\ubd80\uc18c\ud488\\\uc54c\ub370\ubc14\ub780\uc2dc\uacc4\ud0d1.rsm', x, z, 0, 1.4)
                for x, z in ((-95, 250), (95, 575))]
PROPS['far'] += [still('prontera_re\\trees_01.rsm', x, z, z, 1.2) for z in range(-550, 651, 200) for x in (-150, 150)]
FLAMES = {'torch': TORCHES, 'town': [(16, -16), (-16, 16)]}
# The way the town's sun shines (degrees from +Z): from behind the houses, so shadows fall on the square.
SUN = {'town': 265}
# Diffuse and ambient light, where a scene needs more contrast than the plain room.
LIGHT = {'town': (0.62, 0.52), 'cove': (0.75, 0.35), 'lamp': (0.3, 0.7), 'bay': (0.75, 0.35), 'sea': (0.35, 0.5),
         'cave': (0.2, 0.4)}

# Prontera field textures of the game: 256 texels over four tiles (paving over two).
MEADOW = '\ud544\ub4dc\ubc14\ub2e5\\prt_\ucd08\uc6d001.bmp'
SAND = '\ud544\ub4dc\ubc14\ub2e5\\prt_\ud75902.bmp'
PAVING = '\ud544\ub4dc\ubc14\ub2e5\\prt_\ub3c4\uc2dc02.bmp'
SPAN = {MEADOW: 4, SAND: 4, PAVING: 2}


def bitmap(width, height, palette, pixel):
    """Indexed Windows BMP. All texture widths are multiples of four (no row padding)."""
    colors = b''.join(pack('<BBBx', b, g, r) for r, g, b in palette)
    offset = 54 + len(colors)
    size = width * height
    header = pack('<2sI4xI', b'BM', offset + size, offset)
    info = pack('<IiiHHIIiiII', 40, width, height, 1, 8, 0, size, 0, 0, len(palette), 0)
    return header + info + colors + bytes(pixel(x, y) for y in reversed(range(height)) for x in range(width))


def grid(x, y):
    # 64 texels per tile. The two heavy lines share the same atlas with the ordinary squares.
    if 126 <= x < 130 or 126 <= y < 130:
        return 40
    dx, dy = abs((x + 16) % 32 - 15.5), abs((y + 16) % 32 - 15.5)
    if min(dx, dy) < 1 and max(dx, dy) < 6:
        return 126
    if x % 64 in (0, 63) or y % 64 in (0, 63):
        return 159
    return 193


def textures():
    yield 'grid', bitmap(256, 512, [(v, v, v) for v in range(256)], grid)
    # GrassMap samples the bitmap in 64x64 bins and tests the actual green/red and green/blue ratios.
    rng = Random(31)
    greens = [(72 + i, 122 + i, 44 + i) for i in range(32)]
    yield 'grass', bitmap(64, 64, greens, lambda x, y: rng.randrange(len(greens)))


def half(scene):
    columns, rows = SIZES.get(scene, (SIZE, SIZE))
    return columns // 2, rows // 2


def walled(scene, x, z):
    if scene == 'far':
        return x in (-half(scene)[0], half(scene)[0] - 1)
    # wind is seen across the wind (yaw 315), so its walls stand on the other two sides of the corner it faces.
    return (x == -SIZE // 2 if scene == 'wind' else x == SIZE // 2 - 1) or z == SIZE // 2 - 1


def surface(scene, x, z):
    if walled(scene, x, z):
        return WALL, 'grid'
    if scene == 'town':
        return 0, PAVING if abs(x - z) < 5 or x + z < -4 else MEADOW
    if scene == 'far':
        return 0, PAVING if -4 <= x < 4 else MEADOW
    if scene == 'wind':
        return 0, 'grass'
    if scene in ('cove', 'bay', 'sea'):
        return 0, SAND
    if scene == 'wood':
        return 0, MEADOW
    if scene == 'dock' and x + z >= 1:
        return BED, 'grid'
    if -5 <= x < 5 and -5 <= z < 5:
        if scene == 'grass':
            return 0, 'grass'
        if scene == 'water' and not (-1 <= x < 1 and -1 <= z < 1):
            return BED, 'grid'
    return 0, 'grid'


def shore(x, z):
    # A beach with coves: the shallow slope turns every bend of the coarse tiles into a corner of the waterline.
    across, along = (x + z) / 2, x - z
    depth = 2.6 * (across - 1.2 - 1.3 * sin(along * 0.9) - 0.7 * cos(along * 0.43))
    return max(-7.0, min(BED - 0.5, WATER + depth))


def bay(x, z):
    # The waterline runs just past the spawn; the bed is deep enough for the boat four tiles out.
    return max(-4.0, min(BED - 0.5, WATER + 3.2 * ((x + z) / 2 - 0.7 - 0.4 * sin((x - z) * 0.7))))


def corners(scene, x, z):
    # GND order: (x, z), (x + 1, z), (x, z + 1), (x + 1, z + 1).
    h, _ = surface(scene, x, z)
    beach = {'cove': shore, 'bay': bay}.get(scene)
    if beach is None or h == WALL:
        return (h,) * 4
    return tuple(beach(x + (k & 1), z + (k >> 1)) for k in range(4))


def terrain(scene):
    columns, rows = half(scene)
    data = bytearray(pack('<4sBBii', b'GRAT', 1, 2, columns * 4, rows * 4))
    for z in range(rows * 4):
        for x in range(columns * 4):
            y = corners(scene, x // 2 - columns, z // 2 - rows)
            u, v = x % 2 / 2, z % 2 / 2
            at = [(1 - b) * ((1 - a) * y[0] + a * y[1]) + b * ((1 - a) * y[2] + a * y[3])
                  for b in (v, v + 0.5) for a in (u, u + 0.5)]
            middle = sum(at) / 4
            kind = 1 if middle <= WALL else 3 if watery(scene) and middle > WATER else 0
            data.extend(pack('<4fi', *at, kind))
    return data


def watery(scene):
    return scene in ('water', 'dock', 'cove', 'bay')


def lightmap(x, z):
    # lamp: two coloured lamps and a soft shadow, baked as a map's own lightmaps are: a shade that multiplies the
    # ground (alpha) and a light added to it. Texels 1..7 of a tile span its ten units (GroundLightmapSet's UVs).
    shade, light = bytearray(), bytearray()
    for j in range(8):
        for i in range(8):
            wx, wz = x + (i - 0.5) / 6, z + (j - 0.5) / 6
            shade.append(round(255 - 150 * exp(-(hypot(wx - 4, wz - 4) / 6.5) ** 2)))
            warm = exp(-(hypot(wx - 5.5, wz + 2) / 5) ** 2)
            cool = exp(-(hypot(wx + 2, wz - 5.5) / 5) ** 2)
            light += bytes((round(120 * warm + 18 * cool), round(62 * warm + 60 * cool), round(16 * warm + 130 * cool)))
    return bytes(shade + light)


def grid_span(index):
    # Use either side of the line at texel 128 only for the two tiles touching the world axis.
    start = {-1: 1, 0: 2}.get(index, 0)
    return start, start + 1


def ground(scene):
    names = {'backside.bmp': 0}
    tiles = []
    maps = []
    cells = bytearray()

    def face(material, x, z, u, v, shade=255):
        # GroundGeometry::Build writes world positions into each tile, so every face needs its own record.
        index = len(tiles)
        texture = names.setdefault(material if material in SPAN else f'ro_lab_{material}.bmp', len(names))
        if material == 'grid':
            u0, u1 = u[0] / 4, u[1] / 4
            v0, v1 = v[0] / 8, v[1] / 8
        elif material in SPAN:
            span = SPAN[material]
            u0, v0 = x % span / span, z % span / span
            u1, v1 = u0 + 1 / span, v0 + 1 / span
        else:
            u0, u1, v0, v1 = 0, 1, 0, 1
        # TorchFire bakes into individual lightmaps, skipping any shared by several quads.
        own = scene == 'lamp' or scene in FLAMES
        if own or not maps:
            maps.append(lightmap(x, z) if scene == 'lamp' else b'\xff' * 64 + bytes(192))
        tiles.append(pack('<8fhH4B', u0, u1, u0, u1, v0, v0, v1, v1, texture, index if own else 0,
                          shade, shade, shade, 255))
        return index

    def side(edge, neighbor, x, z, span):
        if edge == neighbor:
            return -1
        # Walls are five squares high without relying on texture wrap.
        return face('grid', x, z, span, (3, 8) if WALL in (*edge, *neighbor) else (0, 1))

    columns, rows = half(scene)
    edge, end = columns - 1, rows - 1
    for z in range(-rows, rows):
        for x in range(-columns, columns):
            y = corners(scene, x, z)
            # The top record tints the vertex at this tile's origin, including the adjoining side faces.
            away = x + columns if scene == 'wind' else edge - x
            shade = 255 - 5 * (max(0, 4 - away) + max(0, 4 - (end - z)))
            top = face(surface(scene, x, z)[1], x, z, grid_span(x), grid_span(z), shade)
            # GND side 1 joins the next row. Side 2 joins the next column, with the Z vertex order reversed.
            row = side(y[2:], corners(scene, x, z + 1)[:2], x, z, grid_span(x)) if z < end else -1
            col = side(y[1::2], corners(scene, x + 1, z)[::2], x, z, grid_span(z)[::-1]) if x < edge else -1
            cells.extend(pack('<4f3i', *y, top, row, col))

    header = pack('<4sBBiifii', b'GRGN', 1, 7, columns * 2, rows * 2, TILE, len(names), 80)
    textures = b''.join(pack('<80s', name.encode('cp949')) for name in names)
    lighting = pack('<4i', len(maps), 8, 8, 1) + b''.join(maps)
    return header + textures + lighting + pack('<i', len(tiles)) + b''.join(tiles) + cells


def spatial_tree(scene):
    data = bytearray()

    def node(x, z, end_x, end_z, depth):
        # Match CWorld::InitializeSpatial's inclusive cell bounds and WorldSpatialTree::ReadBounds order.
        cx, cz = (x + end_x) / 2, (z + end_z) / 2
        cy = (TOP + BED) / 2
        data.extend(pack('<12f', end_x, BED, end_z, x, TOP, z, end_x - cx, BED - cy, end_z - cz, cx, cy, cz))
        if depth < 5:
            for z0, z1 in ((z, cz), (cz, end_z)):
                for x0, x1 in ((x, cx), (cx, end_x)):
                    node(x0, z0, x1, z1, depth + 1)

    x, z = (tiles * TILE for tiles in half(scene))
    node(-x, -z, x - 1, z - 1, 0)
    return data


def world(stem, scene):
    name = stem.encode('ascii')
    header = pack('<4sBB40x40s40s40x', b'GRSW', 2, 1, name + b'.gnd', name + b'.gat')
    # Even a dry scene updates the water's animation divisor.
    water = pack('<fifffi', WATER if watery(scene) else 500, 0, 0.4, 2, 50, 3)
    diffuse, ambient = LIGHT.get(scene, (0.38, 0.71))
    lighting = pack('<ii7f', SUN.get(scene, 45), 45, *[diffuse] * 3, *[ambient] * 3, 1)
    x, z = (tiles * TILE for tiles in half(scene))
    props, flames = PROPS.get(scene, []), FLAMES.get(scene, [])
    objects = pack('<5i', -z, z, -x, x, len(flames) + len(props))
    for index, (model, animation, speed, position, rotation, scale) in enumerate(props):
        # RSW 2.1 model record: name, animation, speed, animation type, file, node, position, rotation, scale.
        objects += pack('<i40sifi80s80s9f', 1, f'Lab prop {index}'.encode('ascii'), animation, speed, 0,
                        model.encode('cp949'), b'', *position, *rotation, *scale)
    for x, z in flames:
        # CEffectMaker measures delay in frames. EF_TORCH lasts 250; two overlapping flames are one torch.
        # EF_TORCH lifts the sprite base ten units above its emitter.
        objects += pack('<i80s3fi5f', 4, b'Lab torch', x, TORCH_TOP + 10, z, 47, 125, 1, 1, 0, 0)
    return header + water + lighting + objects + spatial_tree(scene)


def assets():
    # CGameMode::mapName holds 16 bytes: with '.rsw' and its end, a new room's suffix has at most four letters.
    # indoor is the plain room under a name PreviewScene adds to indoorRswTable.txt.
    for scene in ('', 'grass', 'water', *PROPS, 'indoor'):
        stem = f'ro_lab_{scene}' if scene else 'ro_lab'
        yield f'data/{stem}.rsw', world(stem, scene)
        yield f'data/{stem}.gnd', ground(scene)
        yield f'data/{stem}.gat', terrain(scene)
    for material, image in textures():
        yield f'data/texture/ro_lab_{material}.bmp', image


def main():
    (OUT / 'data/texture').mkdir(parents=True, exist_ok=True)
    rc, inc = [], []
    for index, (path, data) in enumerate(assets(), 101):
        (OUT / path).write_bytes(data)
        rc.append(f'{index} RCDATA "../../../previews/room/{path}"\n')
        key = path.replace('/', '\\\\')
        inc.append(f'      {{"{key}", {index}}},\n')
    (OUT / 'RoomAssets.rc').write_bytes(''.join(rc).encode('ascii'))
    (OUT / 'RoomAssets.inc').write_bytes(''.join(inc).encode('ascii'))


if __name__ == '__main__':
    main()
