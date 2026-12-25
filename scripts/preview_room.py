"""Run python scripts/preview_room.py to regenerate PreviewScene's embedded RO maps and textures."""

from math import cos, exp, hypot, sin
from pathlib import Path
from random import Random
from struct import pack


OUT = Path(__file__).resolve().parents[1] / 'previews/room'
SIZE = 20  # GND; twice as many GAT cells. Spawn (20, 20) is at world (2.5, 0, 2.5).
TILE = 10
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
}
FLAMES = {'torch': TORCHES, 'town': [(16, -16), (-16, 16)]}
# The way the town's sun shines (degrees from +Z): from behind the houses, so shadows fall on the square.
SUN = {'town': 265}
# Diffuse and ambient light, where a scene needs more contrast than the plain room.
LIGHT = {'town': (0.62, 0.52), 'cove': (0.75, 0.35), 'lamp': (0.3, 0.7)}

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


def walled(scene, x, z):
    # wind is seen across the wind (yaw 315), so its walls stand on the other two sides of the corner it faces.
    return (x == -SIZE // 2 if scene == 'wind' else x == SIZE // 2 - 1) or z == SIZE // 2 - 1


def surface(scene, x, z):
    if walled(scene, x, z):
        return WALL, 'grid'
    if scene == 'town':
        return 0, PAVING if abs(x - z) < 5 or x + z < -4 else MEADOW
    if scene == 'wind':
        return 0, 'grass'
    if scene == 'cove':
        return 0, SAND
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


def corners(scene, x, z):
    # GND order: (x, z), (x + 1, z), (x, z + 1), (x + 1, z + 1).
    h, _ = surface(scene, x, z)
    if scene != 'cove' or h == WALL:
        return (h,) * 4
    return tuple(shore(x + (k & 1), z + (k >> 1)) for k in range(4))


def terrain(scene):
    w = SIZE * 2
    data = bytearray(pack('<4sBBii', b'GRAT', 1, 2, w, w))
    for z in range(w):
        for x in range(w):
            y = corners(scene, (x - SIZE) // 2, (z - SIZE) // 2)
            u, v = x % 2 / 2, z % 2 / 2
            at = [(1 - b) * ((1 - a) * y[0] + a * y[1]) + b * ((1 - a) * y[2] + a * y[3])
                  for b in (v, v + 0.5) for a in (u, u + 0.5)]
            middle = sum(at) / 4
            kind = 1 if middle <= WALL else 3 if watery(scene) and middle > WATER else 0
            data.extend(pack('<4fi', *at, kind))
    return data


def watery(scene):
    return scene in ('water', 'dock', 'cove')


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

    edge = SIZE // 2 - 1
    for z in range(-SIZE // 2, edge + 1):
        for x in range(-SIZE // 2, edge + 1):
            y = corners(scene, x, z)
            # The top record tints the vertex at this tile's origin, including the adjoining side faces.
            away = x + SIZE // 2 if scene == 'wind' else edge - x
            shade = 255 - 5 * (max(0, 4 - away) + max(0, 4 - (edge - z)))
            top = face(surface(scene, x, z)[1], x, z, grid_span(x), grid_span(z), shade)
            # GND side 1 joins the next row. Side 2 joins the next column, with the Z vertex order reversed.
            row = side(y[2:], corners(scene, x, z + 1)[:2], x, z, grid_span(x)) if z < edge else -1
            col = side(y[1::2], corners(scene, x + 1, z)[::2], x, z, grid_span(z)[::-1]) if x < edge else -1
            cells.extend(pack('<4f3i', *y, top, row, col))

    header = pack('<4sBBiifii', b'GRGN', 1, 7, SIZE, SIZE, TILE, len(names), 80)
    textures = b''.join(pack('<80s', name.encode('cp949')) for name in names)
    lighting = pack('<4i', len(maps), 8, 8, 1) + b''.join(maps)
    return header + textures + lighting + pack('<i', len(tiles)) + b''.join(tiles) + cells


def spatial_tree():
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

    radius = SIZE * TILE // 2
    node(-radius, -radius, radius - 1, radius - 1, 0)
    return data


def world(stem, scene, tree):
    name = stem.encode('ascii')
    header = pack('<4sBB40x40s40s40x', b'GRSW', 2, 1, name + b'.gnd', name + b'.gat')
    # Even a dry scene updates the water's animation divisor.
    water = pack('<fifffi', WATER if watery(scene) else 500, 0, 0.4, 2, 50, 3)
    diffuse, ambient = LIGHT.get(scene, (0.38, 0.71))
    lighting = pack('<ii7f', SUN.get(scene, 45), 45, *[diffuse] * 3, *[ambient] * 3, 1)
    radius = SIZE * TILE // 2
    props, flames = PROPS.get(scene, []), FLAMES.get(scene, [])
    objects = pack('<5i', -radius, radius, -radius, radius, len(flames) + len(props))
    for index, (model, animation, speed, position, rotation, scale) in enumerate(props):
        # RSW 2.1 model record: name, animation, speed, animation type, file, node, position, rotation, scale.
        objects += pack('<i40sifi80s80s9f', 1, f'Lab prop {index}'.encode('ascii'), animation, speed, 0,
                        model.encode('cp949'), b'', *position, *rotation, *scale)
    for x, z in flames:
        # CEffectMaker measures delay in frames. EF_TORCH lasts 250; two overlapping flames are one torch.
        # EF_TORCH lifts the sprite base ten units above its emitter.
        objects += pack('<i80s3fi5f', 4, b'Lab torch', x, TORCH_TOP + 10, z, 47, 125, 1, 1, 0, 0)
    return header + water + lighting + objects + tree


def assets():
    tree = spatial_tree()
    # CGameMode::mapName holds 16 bytes: with '.rsw' and its end, a new room's suffix has at most four letters.
    # indoor is the plain room under a name PreviewScene adds to indoorRswTable.txt.
    for scene in ('', 'grass', 'water', *PROPS, 'indoor'):
        stem = f'ro_lab_{scene}' if scene else 'ro_lab'
        yield f'data/{stem}.rsw', world(stem, scene, tree)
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
