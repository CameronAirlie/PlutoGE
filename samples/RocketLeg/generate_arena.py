"""Regenerate RocketLeg's procedural meshes and generated scene entities (Python 3).

Run from anywhere: ``python samples/RocketLeg/generate_arena.py``. Pass ``--meshes-only``
to rewrite the models and materials without touching the scene, or ``--set-dressing`` /
``--pitch-grass`` to also replace just the stadium scenery (tagged "set-dressing") or the
pitch grass (tagged "pitch-grass") entities.

Meshes (Assets/Models):
  ArenaBanks / ArenaShell   stadium surfaces; static Mesh colliders use these exact
                            triangles through Bullet's concave BVH. Banks have 32
                            segments, plan-view corners 24.
  FieldLines                floor markings (visual only)
  ArenaTrimBlue / Orange    emissive light strips along each team's half of the walls
  CarBody / CarGlass / CarTrim   the low-poly "Breaker" car, in metres, nose towards -Z
  BallPanels / BallAccents  a panelled sphere (truncated icosahedron) of radius ~0.5

Scene (Assets/Scenes/Main.plutoscene): every entity this script creates carries the
"generated" tag and is replaced on the next run; all other entities (gameplay objects,
cameras, user additions) are kept with their tuning. Missing materials are created with
defaults; existing materials are never overwritten, so editor tweaks survive.

Textures: every mesh is written with TEXCOORD_0 in metres (FlatMesh: a world-space box
projection; banks/shell: round the middle ring and up the curve), so a material's UvScale is
repeats per metre. The surface textures in Assets/Textures/Surfaces are CC0 from
ambientCG (README.md, "Stadium surfaces"); the pitch halves and goal floors are built-in cubes,
whose UvScale is their size over the tile size.
"""
from pathlib import Path
import math
import json
import struct
import re
import sys

ROOT = Path(__file__).resolve().parent
ASSETS = ROOT / "Assets"
GENERATED_TAG = "generated"

# Stadium plan, mirrored in Assets/Scripts/Core/ArenaLayout.cs (keep them in step).
# The flat floor is a rounded rectangle (half extents FLOOR_HALF_LENGTH x
# FLOOR_HALF_WIDTH, plan corners of CORNER_RADIUS). Banks of BANK_RADIUS rise to
# vertical walls, which curve into the ceiling from WALL_TOP. Goal mouths sit in
# the end walls at x = +/-GOAL_LINE.
# Proportioned like Rocket League's standard arena at the handling scale (1 uu = 36/2300 m); see ArenaLayout.cs.
FLOOR_HALF_LENGTH = 73.14
FLOOR_HALF_WIDTH = 57.11
CORNER_RADIUS = 12.0
BANK_RADIUS = 7.0
WALL_TOP = 25.0
CEILING = WALL_TOP + BANK_RADIUS
GOAL_LINE = FLOOR_HALF_LENGTH + BANK_RADIUS
GOAL_HALF_WIDTH = 13.98
GOAL_HEIGHT = 10.06
GOAL_DEPTH = 13.77

# The previous (smaller) field, which the pad and kickoff layouts were authored on; they scale with the field.
LAYOUT_SCALE_X = (FLOOR_HALF_LENGTH + BANK_RADIUS) / 67.0
LAYOUT_SCALE_Z = (FLOOR_HALF_WIDTH + BANK_RADIUS) / 48.0


# ---- Mesh writing --------------------------------------------------------------------

def write_glb(name, vertices, normals, faces, uvs=None):
    """Writes one primitive (positions, normals, optional TEXCOORD_0, uint32 triangles) as Models/<name>.glb.
    UVs are in metres (materials tile them with UvScale = repeats per metre)."""
    positions = b"".join(struct.pack("<3f", *v) for v in vertices)
    normal_data = b"".join(struct.pack("<3f", *n) for n in normals)
    uv_data = b"".join(struct.pack("<2f", *t) for t in uvs) if uvs else b""
    indices = b"".join(struct.pack("<3I", *f) for f in faces)
    binary = positions + normal_data + uv_data + indices
    attributes = {"POSITION": 0, "NORMAL": 1}
    views = [
        {"buffer": 0, "byteOffset": 0, "byteLength": len(positions), "target": 34962},
        {"buffer": 0, "byteOffset": len(positions), "byteLength": len(normal_data), "target": 34962}]
    accessors = [
        {"bufferView": 0, "componentType": 5126, "count": len(vertices), "type": "VEC3",
         "min": [min(v[i] for v in vertices) for i in range(3)], "max": [max(v[i] for v in vertices) for i in range(3)]},
        {"bufferView": 1, "componentType": 5126, "count": len(vertices), "type": "VEC3"}]
    if uvs:
        assert len(uvs) == len(vertices)
        attributes["TEXCOORD_0"] = len(accessors)
        views.append({"buffer": 0, "byteOffset": len(positions)+len(normal_data), "byteLength": len(uv_data), "target": 34962})
        accessors.append({"bufferView": len(views)-1, "componentType": 5126, "count": len(vertices), "type": "VEC2"})
    views.append({"buffer": 0, "byteOffset": len(positions)+len(normal_data)+len(uv_data), "byteLength": len(indices), "target": 34963})
    accessors.append({"bufferView": len(views)-1, "componentType": 5125, "count": len(faces)*3, "type": "SCALAR"})
    gltf = {
        "asset": {"version": "2.0", "generator": "RocketLeg generate_arena.py"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": name}],
        "meshes": [{"name": name, "primitives": [{"attributes": attributes, "indices": len(accessors)-1}]}],
        "buffers": [{"byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    metadata = json.dumps(gltf, separators=(",", ":")).encode()
    metadata += b" " * (-len(metadata) % 4)
    data = struct.pack("<III", 0x46546c67, 2, 28+len(metadata)+len(binary))
    data += struct.pack("<II", len(metadata), 0x4e4f534a) + metadata
    data += struct.pack("<II", len(binary), 0x004e4942) + binary
    folder = ASSETS / "Models"
    folder.mkdir(exist_ok=True)
    (folder / (name + ".glb")).write_bytes(data)


def sub(a, b): return [a[i]-b[i] for i in range(3)]
def add(a, b): return [a[i]+b[i] for i in range(3)]
def scale(a, s): return [x*s for x in a]
def cross(u, v): return [u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]]
def dot(u, v): return sum(u[i]*v[i] for i in range(3))
def normalize(a):
    length = math.sqrt(dot(a, a)) or 1.0
    return [x/length for x in a]


def smooth_normals(vertices, faces):
    normals = [[0.0]*3 for _ in vertices]
    for f in faces:
        a, b, c = [vertices[i] for i in f]
        n = cross(sub(b, a), sub(c, a))
        assert dot(n, n) > 1e-12, "Degenerate triangle"
        for index in f:
            normals[index] = add(normals[index], n)
    return [normalize(n) for n in normals]


class FlatMesh:
    """Accumulates faceted polygons: every polygon gets its own vertices and face normal."""

    def __init__(self):
        self.vertices, self.normals, self.faces, self.uvs = [], [], [], []

    @staticmethod
    def box_uv(p, n):
        """World-space box projection in metres: the plane the face's dominant normal axis looks along."""
        ax, ay, az = abs(n[0]), abs(n[1]), abs(n[2])
        if ay >= ax and ay >= az:
            return [p[0], p[2]]
        if ax >= az:
            return [p[2] * (1 if n[0] < 0 else -1), -p[1]]
        return [p[0] * (1 if n[2] > 0 else -1), -p[1]]

    def polygon(self, points, outward_hint=None):
        """A planar convex polygon. Winding is flipped if needed to face outward_hint."""
        n = normalize(cross(sub(points[1], points[0]), sub(points[2], points[0])))
        if outward_hint is not None and dot(n, outward_hint) < 0:
            points = points[::-1]
            n = scale(n, -1)
        start = len(self.vertices)
        self.vertices += [list(p) for p in points]
        self.normals += [n] * len(points)
        self.uvs += [self.box_uv(p, n) for p in points]
        self.faces += [(start, start+i, start+i+1) for i in range(1, len(points)-1)]

    def box(self, lo, hi):
        x0, y0, z0 = lo
        x1, y1, z1 = hi
        centre = [(x0+x1)/2, (y0+y1)/2, (z0+z1)/2]
        corners = [[x, y, z] for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
        for axis in range(3):
            for side in (0, 1):
                quad = [c for c in corners if c[axis] == (lo, hi)[side][axis]]
                # Order the four corners around the face.
                u, v = [a for a in range(3) if a != axis]
                quad.sort(key=lambda c: math.atan2(c[v]-centre[v], c[u]-centre[u]))
                self.polygon(quad, [(-1, 1)[side] if a == axis else 0 for a in range(3)])

    def loft(self, sections):
        """Joins equal-length convex rings into a closed hull, capping both ends."""
        centroid = lambda points: [sum(p[a] for p in points)/len(points) for a in range(3)]
        centres = [centroid(s) for s in sections]
        centre = centroid(centres)
        count = len(sections[0])
        for j in range(len(sections)-1):
            axis = centroid([centres[j], centres[j+1]])
            for i in range(count):
                k = (i+1) % count
                quad = [sections[j][i], sections[j][k], sections[j+1][k], sections[j+1][i]]
                # Outward is away from the hull's axis between these two rings.
                self.polygon(quad, sub(centroid(quad), axis))
        for ring, ring_centre in ((sections[0], centres[0]), (sections[-1], centres[-1])):
            self.polygon(list(ring), sub(ring_centre, centre))

    def write(self, name):
        write_glb(name, self.vertices, self.normals, self.faces, self.uvs)


# ---- Stadium -------------------------------------------------------------------------

def ring(offset, y, split_goals=True):
    """A rounded rectangle offset outward from the floor edge; corner centres stay fixed."""
    radius = CORNER_RADIUS + offset
    cx0, cz0 = FLOOR_HALF_LENGTH - CORNER_RADIUS, FLOOR_HALF_WIDTH - CORNER_RADIUS
    points = []
    for cx, cz, start in [(cx0, cz0, 0), (-cx0, cz0, 90), (-cx0, -cz0, 180), (cx0, -cz0, 270)]:
        for i in range(25):
            a = math.radians(start + i * 90 / 24)
            points.append((cx + radius * math.cos(a), y, cz + radius * math.sin(a)))
        # Split end lines at goalposts, allowing a precise eight-unit half-mouth.
        if split_goals and cx < 0 < cz:
            points.extend([(cx-radius, y, GOAL_HALF_WIDTH), (cx-radius, y, -GOAL_HALF_WIDTH)])
        if split_goals and cz < 0 < cx:
            points.extend([(cx+radius, y, -GOAL_HALF_WIDTH), (cx+radius, y, GOAL_HALF_WIDTH)])
    return points


def in_goal_mouth(a, b, top):
    return top <= GOAL_HEIGHT and abs(a[0]) > FLOOR_HALF_LENGTH - 1 and abs(b[0]) > FLOOR_HALF_LENGTH - 1 and abs(a[2]) <= GOAL_HALF_WIDTH and abs(b[2]) <= GOAL_HALF_WIDTH


def write_stadium_mesh(name, rows, ceiling=False):
    """Rings of perimeter points joined into a smooth surface. UVs (metres): u runs round the rings (the middle ring's length), v up the
    cross-section. The ring's first column is repeated at the end so u does not wrap back across the last quad;
    normals come from the closed surface, so the seam shades smoothly (the mesh collider ignores the duplicate)."""
    vertices = [v for row in rows for v in row]
    count = len(rows[0])
    faces = []
    for j in range(len(rows)-1):
        for i in range(count):
            k = (i+1) % count
            if in_goal_mouth(rows[j][i], rows[j][k], rows[j+1][i][1]):
                continue
            # Counterclockwise perimeter in XZ: these faces point into the arena.
            q = (j*count+i, j*count+k, (j+1)*count+k, (j+1)*count+i)
            faces.extend([(q[0], q[1], q[2]), (q[0], q[2], q[3])])
    if ceiling:
        centre = len(vertices)
        vertices.append((0, CEILING, 0))
        start = (len(rows)-1)*count
        faces.extend([(centre, start+i, start+(i+1) % count) for i in range(count)])
    normals = smooth_normals(vertices, faces)

    # Re-index with the seam column duplicated: column i of row j -> j*(count+1)+i, column count = copy of 0.
    # Every row takes u from the middle row. Rows are offset rings, longer round the corners the further out they
    # are, so measuring u along each row's own length shears the texture more at every corner (44 m across the
    # banks by the last one). With one shared u the straights are exact and the corners, which curve both ways and
    # cannot map flat, only stretch (0.7x at the floor to 1.1x at the top of the banks).
    stride = count + 1
    reference = rows[len(rows) // 2]
    along = [0.0]
    for i in range(1, stride):
        along.append(along[-1] + math.dist(reference[i-1], reference[i % count]))
    seamed, seamed_normals, uvs = [], [], []
    up = [0.0] * count
    for j, row in enumerate(rows):
        if j:
            up = [up[i] + math.dist(rows[j-1][i], row[i]) for i in range(count)]
        for i in range(stride):
            source = i % count
            seamed.append(row[source])
            seamed_normals.append(normals[j*count + source])
            uvs.append([along[i], up[source]])
    remap = lambda index, wrapped: (index // count) * stride + (count if wrapped else index % count)
    seamed_faces = []
    for face in faces:
        if ceiling and centre in face:
            continue
        columns = [index % count for index in face]
        # The quad joining column count-1 to column 0 takes the duplicate seam column instead.
        wraps = count - 1 in columns and 0 in columns
        seamed_faces.append(tuple(remap(index, wraps and index % count == 0) for index in face))
    if ceiling:
        cap = len(seamed)
        seamed.append(vertices[centre])
        seamed_normals.append(normals[centre])
        uvs.append([0.0, up[0]])
        start = (len(rows)-1)*stride
        seamed_faces.extend([(cap, start+i, start+i+1) for i in range(count)])
    write_glb(name, seamed, seamed_normals, seamed_faces, uvs)


def split_at_halfway(points):
    """Inserts a point wherever a closed ring crosses x = 0, so halves can be told apart."""
    result = []
    for i, a in enumerate(points):
        b = points[(i+1) % len(points)]
        result.append(a)
        if (a[0] < 0) != (b[0] < 0) and abs(a[0]-b[0]) > 1e-6:
            t = a[0] / (a[0]-b[0])
            result.append((0.0, a[1] + (b[1]-a[1])*t, a[2] + (b[2]-a[2])*t))
    return result


def write_trims():
    """Emissive bands on the vertical walls, one mesh per team half."""
    # (bottom, top, crosses goal mouths): one just above the banks, one under the roof curve.
    bands = [(BANK_RADIUS + 0.25, BANK_RADIUS + 0.65, True), (WALL_TOP - 0.8, WALL_TOP - 0.4, False)]
    meshes = {"Blue": FlatMesh(), "Orange": FlatMesh()}
    inset = BANK_RADIUS - 0.04  # just inside the wall face
    for bottom, top, skip_goals in bands:
        lower = split_at_halfway(ring(inset, bottom))
        upper = split_at_halfway(ring(inset, top))
        for i in range(len(lower)):
            k = (i+1) % len(lower)
            a, b = lower[i], lower[k]
            if math.dist(a, b) < 1e-5 or (skip_goals and in_goal_mouth(a, b, bottom)):
                continue
            team = "Blue" if (a[0] + b[0]) < 0 else "Orange"
            mid = [(a[0]+b[0])/2, 0, (a[2]+b[2])/2]
            meshes[team].polygon([a, b, upper[k], upper[i]], scale(normalize(mid), -1))
    for team, mesh in meshes.items():
        mesh.write("ArenaTrim" + team)


def bank_point(sign, theta, z, lift=0.0):
    """A point on the end-wall bank at angle theta (0 = floor, pi/2 = wall), lifted along its inward normal."""
    x = FLOOR_HALF_LENGTH + BANK_RADIUS*math.sin(theta) - lift*math.sin(theta)
    y = BANK_RADIUS*(1 - math.cos(theta)) + lift*math.cos(theta)
    return [sign*x, y, z]


def write_goal_cheeks(segments=32):
    """Fills the sides of the bank cut-out in front of each goal mouth.

    The banks are cut away in front of each goal so the ball can roll in on the
    floor. These plates close the cut's sides under the bank curve, flush with
    the bank surface, so the goal reads as a mouth in the wall rather than a box
    standing in front of it. They face into the cut and are also the colliders.
    """
    mesh = FlatMesh()
    for sign in (-1, 1):
        for side in (-1, 1):
            z = side*GOAL_HALF_WIDTH
            corner = [sign*GOAL_LINE, 0.0, z]
            # Both ends of the arc are tangent points seen from the corner, so a fan stays inside the region.
            arc = [bank_point(sign, (math.pi/2)*i/segments, z) for i in range(segments+1)]
            for a, b in zip(arc, arc[1:]):
                mesh.polygon([corner, a, b], [0, 0, -side])
    mesh.write("GoalCheeks")


def write_goal_frames(segments=32, width=0.45, lift=0.03):
    """Emissive team trim outlining each goal mouth: up the cut bank edges, the wall jambs and the crossbar."""
    for sign, team in ((-1, "Blue"), (1, "Orange")):
        mesh = FlatMesh()
        inward = [-sign, 0, 0]
        for side in (-1, 1):
            z0, z1 = side*GOAL_HALF_WIDTH, side*(GOAL_HALF_WIDTH + width)
            for i in range(segments):
                t0, t1 = (math.pi/2)*i/segments, (math.pi/2)*(i+1)/segments
                mid = (t0 + t1)/2
                normal = [-sign*math.sin(mid), math.cos(mid), 0]
                mesh.polygon([bank_point(sign, t0, z0, lift), bank_point(sign, t1, z0, lift),
                              bank_point(sign, t1, z1, lift), bank_point(sign, t0, z1, lift)], normal)
            x = sign*(GOAL_LINE - lift)
            top = GOAL_HEIGHT + width
            mesh.polygon([[x, BANK_RADIUS, z0], [x, top, z0], [x, top, z1], [x, BANK_RADIUS, z1]], inward)
        x = sign*(GOAL_LINE - lift)
        half = GOAL_HALF_WIDTH
        mesh.polygon([[x, GOAL_HEIGHT, -half], [x, GOAL_HEIGHT + width, -half],
                      [x, GOAL_HEIGHT + width, half], [x, GOAL_HEIGHT, half]], inward)
        mesh.write("GoalFrame" + team)


def write_field_lines():
    mesh = FlatMesh()
    y, up = 0.012, [0, 1, 0]
    def quad(x0, z0, x1, z1):
        mesh.polygon([[x0, y, z0], [x1, y, z0], [x1, y, z1], [x0, y, z1]], up)
    def annulus(cx, cz, inner, outer, segments=72):
        for i in range(segments):
            a0, a1 = 2*math.pi*i/segments, 2*math.pi*(i+1)/segments
            mesh.polygon([[cx+inner*math.cos(a0), y, cz+inner*math.sin(a0)], [cx+outer*math.cos(a0), y, cz+outer*math.sin(a0)],
                          [cx+outer*math.cos(a1), y, cz+outer*math.sin(a1)], [cx+inner*math.cos(a1), y, cz+inner*math.sin(a1)]], up)
    quad(-0.15, -(FLOOR_HALF_WIDTH-0.4), 0.15, FLOOR_HALF_WIDTH-0.4)   # halfway line
    annulus(0, 0, 11.6, 12.0)                    # centre circle
    annulus(0, 0, 0.0001, 0.45, 24)              # centre spot
    w, box_half = 0.3, GOAL_HALF_WIDTH + 6
    for sign in (-1, 1):
        # Goal box from the floor edge 12 m out, 6 m wider than the mouth each side.
        edge, depth = sign*(FLOOR_HALF_LENGTH-0.4), sign*(FLOOR_HALF_LENGTH-12)
        x0, x1 = sorted((edge, depth))
        quad(x0, -box_half-w/2, x1, -box_half+w/2)
        quad(x0, box_half-w/2, x1, box_half+w/2)
        quad(depth-w/2, -box_half, depth+w/2, box_half)
    # Boundary line just inside the floor edge.
    inner, outer = ring(-0.9, y, split_goals=False), ring(-0.6, y, split_goals=False)
    for i in range(len(inner)):
        k = (i+1) % len(inner)
        if math.dist(inner[i], inner[k]) > 1e-5:
            mesh.polygon([inner[i], outer[i], outer[k], inner[k]], up)
    mesh.write("FieldLines")


# ---- Set dressing: the stadium around the arena ---------------------------------------
# Everything here is scenery outside the glass: no colliders and shadowless materials (so the
# field's light is unchanged), except the roof, which shadows the stands and the pitch's edge.
# It is static (as a moving caster its bounds made shadowmask filter most of the screen) and
# lightmapped at a quarter of the arena's density, so the roof's shadow is baked. Under
# shadowmask a static mesh needs lightmap texels or an ambient volume for its static shadows:
# with Lightmap Scale 0 and no volume it shows realtime shadows only near the cars. The far
# plaza and skyline, seen only beyond the stands, stay at scale 0.
# Offsets are from the floor edge, like ring(); the glass wall stands at BANK_RADIUS.

STAND_FRONT = 10.0          # stand fascia, 3 m behind the glass wall
STAND_BASE = 10.0           # first row height, clear of the goal roofs
LOWER_ROWS, LOWER_DEPTH, LOWER_RISE = 14, 1.0, 0.5
WALKWAY_DEPTH, WALKWAY_RISE = 3.0, 2.5
UPPER_ROWS, UPPER_DEPTH, UPPER_RISE = 18, 0.95, 0.62
ROOF_HEIGHT, ROOF_INNER, ROOF_THICKNESS = 38.0, 20.0, 1.4
AISLE_SPACING = 16.0


def stand_rows():
    """(offset, height, depth) for every seating row, lower tier then upper, and the walkway between them."""
    rows, offset, height = [], STAND_FRONT, STAND_BASE
    for _ in range(LOWER_ROWS):
        rows.append((offset, height, LOWER_DEPTH))
        offset, height = offset + LOWER_DEPTH, height + LOWER_RISE
    walkway = (offset, height)
    offset, height = offset + WALKWAY_DEPTH, height + WALKWAY_RISE
    for _ in range(UPPER_ROWS):
        rows.append((offset, height, UPPER_DEPTH))
        offset, height = offset + UPPER_DEPTH, height + UPPER_RISE
    return rows, walkway, (offset, height)


def ring_samples(offset, y, spacing, phase=0.0):
    """Evenly spaced points round ring(offset), each with its tangent and outward normal (y = 0)."""
    points = ring(offset, y, split_goals=False)
    lengths = [math.dist(points[i], points[(i+1) % len(points)]) for i in range(len(points))]
    total, samples, s, i, start = sum(lengths), [], phase, 0, 0.0
    while s < total:
        while start + lengths[i] < s:
            start += lengths[i]
            i += 1
        a, b = points[i], points[(i+1) % len(points)]
        t = (s - start) / max(lengths[i], 1e-9)
        p = [a[k] + (b[k]-a[k])*t for k in range(3)]
        tangent = normalize(sub(b, a))
        normal = [tangent[2], 0.0, -tangent[0]]
        if dot(normal, [p[0], 0.0, p[2]]) < 0:
            normal = scale(normal, -1)
        samples.append((p, tangent, normal, s))
        s += spacing
    return samples


def oriented_box(mesh, centre, tangent, normal, size, faces=("front", "back", "top", "bottom", "left", "right")):
    """A box sized (along tangent, up, along normal) around centre; 'front' faces against the normal (towards the arena)."""
    up = [0.0, 1.0, 0.0]
    hx, hy, hz = size[0]/2, size[1]/2, size[2]/2
    corner = lambda sx, sy, sz: add(add(add(centre, scale(tangent, sx*hx)), scale(up, sy*hy)), scale(normal, sz*hz))
    quads = {
        "front": ([corner(-1, -1, -1), corner(1, -1, -1), corner(1, 1, -1), corner(-1, 1, -1)], scale(normal, -1)),
        "back": ([corner(-1, -1, 1), corner(1, -1, 1), corner(1, 1, 1), corner(-1, 1, 1)], normal),
        "top": ([corner(-1, 1, -1), corner(1, 1, -1), corner(1, 1, 1), corner(-1, 1, 1)], up),
        "bottom": ([corner(-1, -1, -1), corner(1, -1, -1), corner(1, -1, 1), corner(-1, -1, 1)], [0, -1, 0]),
        "left": ([corner(-1, -1, -1), corner(-1, 1, -1), corner(-1, 1, 1), corner(-1, -1, 1)], scale(tangent, -1)),
        "right": ([corner(1, -1, -1), corner(1, 1, -1), corner(1, 1, 1), corner(1, -1, 1)], tangent),
    }
    for face in faces:
        points, hint = quads[face]
        mesh.polygon(points, hint)


def ring_strip(meshes, a_offset, a_y, b_offset, b_y, facing):
    """A band joining two rings. meshes is one FlatMesh or a {"Blue", "Orange"} pair split at halfway.
    facing: "up", "down", "in" (towards the arena) or "out"."""
    lower = split_at_halfway(ring(a_offset, a_y, split_goals=False))
    upper = split_at_halfway(ring(b_offset, b_y, split_goals=False))
    for i in range(len(lower)):
        k = (i+1) % len(lower)
        a, b = lower[i], lower[k]
        if math.dist(a, b) < 1e-5:
            continue
        mid = normalize([(a[0]+b[0])/2, 0, (a[2]+b[2])/2])
        hint = {"up": [0, 1, 0], "down": [0, -1, 0], "in": scale(mid, -1), "out": mid}[facing]
        mesh = meshes if isinstance(meshes, FlatMesh) else meshes["Blue" if (a[0]+b[0]) < 0 else "Orange"]
        mesh.polygon([a, b, upper[k], upper[i]], hint)


def write_set_dressing(seed=7):
    import random
    rng = random.Random(seed)
    rows, walkway, (back_offset, back_height) = stand_rows()

    # Stands: concrete treads and walls, team-coloured seat risers.
    concrete = FlatMesh()
    seats = {"Blue": FlatMesh(), "Orange": FlatMesh()}
    ribbons = {"Blue": FlatMesh(), "Orange": FlatMesh()}
    ring_strip(concrete, STAND_FRONT, -0.05, STAND_FRONT, STAND_BASE, "in")            # front fascia
    ring_strip(ribbons, STAND_FRONT - 0.03, STAND_BASE - 1.3, STAND_FRONT - 0.03, STAND_BASE - 0.4, "in")
    for offset, height, depth in rows:
        ring_strip(concrete, offset, height, offset + depth, height, "up")
    for (offset, height, depth), (next_offset, next_height, _) in zip(rows, rows[1:]):
        if abs(next_offset - (offset + depth)) < 1e-6:
            ring_strip(seats, offset + depth, height, offset + depth, next_height, "in")
    w_offset, w_height = walkway
    ring_strip(seats, w_offset, w_height - LOWER_RISE, w_offset, w_height, "in")
    ring_strip(concrete, w_offset, w_height, w_offset + WALKWAY_DEPTH, w_height, "up")
    ring_strip(concrete, w_offset + WALKWAY_DEPTH, w_height, w_offset + WALKWAY_DEPTH, w_height + WALKWAY_RISE, "in")
    ring_strip(ribbons, w_offset + WALKWAY_DEPTH - 0.03, w_height + 0.8, w_offset + WALKWAY_DEPTH - 0.03,
               w_height + 1.7, "in")
    parapet = back_height + 1.2
    ring_strip(concrete, back_offset, back_height - UPPER_RISE, back_offset, parapet, "in")
    ring_strip(concrete, back_offset, parapet, back_offset + 0.6, parapet, "up")
    ring_strip(concrete, back_offset + 0.6, -0.05, back_offset + 0.6, parapet, "out")   # outer facade
    ring_strip(ribbons, back_offset + 0.63, parapet - 1.6, back_offset + 0.63, parapet - 0.9, "out")

    # Facade fins and roof columns around the outside of the bowl.
    roof = FlatMesh()
    for p, tangent, normal, _ in ring_samples(back_offset + 0.6, 0, 9.0):
        oriented_box(roof, add(p, [normal[0]*0.6, ROOF_HEIGHT/2, normal[2]*0.6]), tangent, normal,
                     (0.9, ROOF_HEIGHT + ROOF_THICKNESS, 1.2), faces=("back", "left", "right", "front"))
    # Cantilevered roof ring over the stands, open above the arena.
    top, bottom = ROOF_HEIGHT + ROOF_THICKNESS/2, ROOF_HEIGHT - ROOF_THICKNESS/2
    outer = back_offset + 1.8
    ring_strip(roof, ROOF_INNER, top, outer, top, "up")
    ring_strip(roof, ROOF_INNER, bottom, outer, bottom, "down")
    ring_strip(roof, ROOF_INNER, bottom, ROOF_INNER, top, "in")
    ring_strip(roof, outer, bottom, outer, top, "out")
    ring_strip(ribbons, ROOF_INNER - 0.03, bottom + 0.25, ROOF_INNER - 0.03, top - 0.25, "in")

    # Floodlight banks under the roof's inner edge, tipped towards the pitch.
    lamps = FlatMesh()
    for p, tangent, normal, _ in ring_samples(ROOF_INNER + 1.2, bottom - 0.45, 7.0, phase=3.5):
        for along in (-0.9, 0.0, 0.9):
            centre = add(p, scale(tangent, along))
            oriented_box(lamps, centre, tangent, normal, (0.75, 0.6, 0.45), faces=("front", "bottom"))

    # Big screens hung from the roof above each end, facing down the pitch.
    screens = FlatMesh()
    for sign in (-1, 1):
        centre = [sign*(FLOOR_HALF_LENGTH + ROOF_INNER - 2.0), ROOF_HEIGHT - 6.5, 0.0]
        tangent, normal = [0.0, 0.0, -sign*1.0], [sign*1.0, 0.0, 0.0]
        oriented_box(screens, centre, tangent, normal, (22.0, 9.0, 0.6))
        border = ribbons["Blue" if sign < 0 else "Orange"]
        for dy, height in ((4.75, 0.5), (-4.75, 0.5)):
            oriented_box(border, add(centre, [-sign*0.05, dy, 0]), tangent, normal, (23.0, height, 0.6), faces=("front", "bottom", "top"))
        for dz in (-11.25, 11.25):
            oriented_box(border, [centre[0] - sign*0.05, centre[1], dz], tangent, normal, (0.5, 10.0, 0.6), faces=("front", "left", "right"))
        oriented_box(roof, add(centre, [sign*0.5, 0, 0]), tangent, normal, (23.0, 10.0, 0.5), faces=("back", "top", "left", "right"))
        for z in (-8.0, 8.0):
            oriented_box(roof, [centre[0] + sign*0.3, ROOF_HEIGHT - 1.5, z], tangent, normal, (0.25, 3.0, 0.25))

    # Crowd: a block per spectator, leaning to the home team's colour in each half.
    crowd = {name: FlatMesh() for name in ("Light", "Dark", "Blue", "Orange")}
    for index, (offset, height, depth) in enumerate(rows):
        occupancy = 0.82 if index < LOWER_ROWS else 0.66
        for p, tangent, normal, s in ring_samples(offset + depth*0.55, height, 0.82, phase=rng.random()*0.8):
            if s % AISLE_SPACING < 1.4 or rng.random() > occupancy:
                continue
            team = "Blue" if p[0] < 0 else "Orange"
            pick = rng.random()
            colour = team if pick < 0.45 else "Light" if pick < 0.7 else "Dark" if pick < 0.93 else \
                ("Orange" if team == "Blue" else "Blue")
            standing = rng.random() < 0.18
            tall = (1.15 if standing else 0.72) + rng.uniform(-0.06, 0.08)
            centre = add(p, [0.0, tall/2, 0.0])
            oriented_box(crowd[colour], centre, tangent, normal, (rng.uniform(0.42, 0.54), tall, 0.34), faces=("front", "top"))

    # The plaza round the stadium and a distant skyline.
    ground = FlatMesh()
    extent = 320.0
    ground.polygon([[-extent, -0.05, -extent], [extent, -0.05, -extent], [extent, -0.05, extent], [-extent, -0.05, extent]], [0, 1, 0])
    paving = FlatMesh()
    concourse = back_offset + 22.0
    ring_strip(paving, back_offset + 0.6, 0.0, concourse, 0.0, "up")
    ring_strip(paving, concourse, -0.05, concourse, 0.0, "out")
    for p, tangent, normal, _ in ring_samples(concourse - 3.0, 0.0, 14.0):
        oriented_box(roof, add(p, [0, 3.0, 0]), tangent, normal, (0.25, 6.0, 0.25), faces=("front", "back", "left", "right"))
        oriented_box(lamps, add(p, [0, 6.15, 0]), tangent, normal, (0.9, 0.3, 0.9), faces=("bottom", "front", "back", "left", "right"))
    towers, windows = FlatMesh(), FlatMesh()
    for i in range(46):
        angle = 2*math.pi*(i + rng.uniform(-0.3, 0.3))/46
        radius = rng.uniform(175.0, 245.0)
        centre_xz = [math.cos(angle)*radius, 0.0, math.sin(angle)*radius]
        normal = normalize(centre_xz)                 # away from the arena
        tangent = [-normal[2], 0.0, normal[0]]
        width, depth, height = rng.uniform(14, 30), rng.uniform(12, 24), rng.uniform(18, 80)
        oriented_box(towers, add(centre_xz, [0, height/2, 0]), tangent, normal, (width, height, depth),
                     faces=("front", "top", "left", "right"))
        # Lit window bands on the face towards the arena.
        y = 6.0
        while y < height - 3:
            if rng.random() < 0.55:
                span = width*rng.uniform(0.3, 0.85)
                along = rng.uniform(-(width-span)/2, (width-span)/2)
                band = add(add(centre_xz, scale(tangent, along)), [0, y, 0])
                band = add(band, scale(normal, -depth/2 - 0.05))
                oriented_box(windows, band, tangent, normal, (span, 1.1, 0.02), faces=("front",))
            y += 4.0

    concrete.write("SetStandsConcrete")
    for team in ("Blue", "Orange"):
        seats[team].write("SetSeats" + team)
        ribbons[team].write("SetRibbon" + team)
    for name, mesh in crowd.items():
        mesh.write("SetCrowd" + name)
    roof.write("SetRoof")
    lamps.write("SetLamps")
    screens.write("SetScreens")
    ground.write("SetGround")
    paving.write("SetPaving")
    towers.write("SetSkyline")
    windows.write("SetSkylineWindows")


SET_DRESSING = [  # (name, model, material, lightmap scale)
    ("Stands", "SetStandsConcrete", "StandConcrete", 0.25),
    ("Blue Seats", "SetSeatsBlue", "StandSeatsBlue", 0.25),
    ("Orange Seats", "SetSeatsOrange", "StandSeatsOrange", 0.25),
    ("Blue Ribbons", "SetRibbonBlue", "TrimBlue", 0.25),
    ("Orange Ribbons", "SetRibbonOrange", "TrimOrange", 0.25),
    ("Crowd Light", "SetCrowdLight", "CrowdLight", 0.25),
    ("Crowd Dark", "SetCrowdDark", "CrowdDark", 0.25),
    ("Crowd Blue", "SetCrowdBlue", "CrowdBlue", 0.25),
    ("Crowd Orange", "SetCrowdOrange", "CrowdOrange", 0.25),
    ("Roof", "SetRoof", "RoofSteel", 0.25),
    ("Floodlights", "SetLamps", "FloodLamp", 0.25),
    ("Big Screens", "SetScreens", "BigScreen", 0.25),
    ("Plaza", "SetGround", "Plaza", 0.0),
    ("Concourse", "SetPaving", "Paving", 0.25),
    ("Skyline", "SetSkyline", "Skyline", 0.0),
    ("Skyline Windows", "SetSkylineWindows", "SkylineWindows", 0.0),
]
SET_DRESSING_TAG = "set-dressing"


def set_dressing_entities(e, parent=0):
    group = e.add("Set Dressing", (0, 0, 0), parent=parent, tags=(SET_DRESSING_TAG,))
    for name, model, material, lightmap_scale in SET_DRESSING:
        e.add(name, (0, 0, 0), parent=group, tags=(SET_DRESSING_TAG,),
              components=(mesh(f"project://Models/{model}.glb", material, lightmap_uvs=lightmap_scale > 0,
                               lightmap_scale=lightmap_scale),))


def replace_set_dressing():
    """Swaps only the set-dressing entities in Main.plutoscene, leaving everything else as it is."""
    scene_path = ASSETS / "Scenes/Main.plutoscene"
    text = scene_path.read_text()
    blocks = re.split(r"(?=^ENTITY\t)", text, flags=re.M)
    kept = [b for b in blocks[1:] if not re.search(rf"^TAGS\t\d+\t\d+\t.*\b{SET_DRESSING_TAG}\b", b, flags=re.M)]
    e = Entities(max(int(b.split("\t", 2)[1]) for b in kept) + 1)
    set_dressing_entities(e)
    scene_path.write_text(blocks[0] + "".join(kept) + e.text, newline="\n")


# ---- Car: "Breaker", an original low wedge with a set-back cabin --------------------

def car_section(z, half_width, bottom, top, shoulder=0.55, taper=0.86):
    """A bevelled cross-section ring at depth z (counterclockwise seen from the front)."""
    mid = bottom + (top-bottom)*shoulder
    return [[half_width, bottom, z], [half_width, mid, z], [half_width*taper, top, z],
            [-half_width*taper, top, z], [-half_width, mid, z], [-half_width, bottom, z]]


def write_car():
    body = FlatMesh()
    # z, half width, bottom, top: nose (-Z) to tail (+Z).
    profile = [(-1.10, 0.46, -0.07, 0.00), (-1.02, 0.56, -0.12, 0.09), (-0.62, 0.60, -0.12, 0.19),
               (-0.22, 0.60, -0.12, 0.25), (0.55, 0.60, -0.12, 0.29), (0.92, 0.59, -0.10, 0.30),
               (1.04, 0.54, -0.04, 0.25)]
    body.loft([car_section(*p) for p in profile])
    # Flared wheel arches over each wheel.
    for x in (-1, 1):
        for z in (-0.72, 0.72):
            lo, hi = sorted((x*0.52, x*0.68))
            body.box([lo, 0.02, z-0.36], [hi, 0.22, z+0.36])
    body.write("CarBody")

    glass = FlatMesh()
    cabin = [(-0.24, 0.50, 0.24, 0.26, 0.2, 0.98), (0.02, 0.43, 0.24, 0.60, 0.15, 0.82),
             (0.42, 0.41, 0.26, 0.61, 0.15, 0.80), (0.80, 0.48, 0.27, 0.32, 0.2, 0.95)]
    glass.loft([car_section(z, w, b, t, s, tp) for z, w, b, t, s, tp in cabin])
    glass.write("CarGlass")

    trim = FlatMesh()
    trim.box([-0.60, -0.16, -1.14], [0.60, -0.09, -0.92])   # front splitter
    trim.box([-0.62, -0.15, -0.36], [-0.58, -0.05, 0.36])   # side skirts
    trim.box([0.58, -0.15, -0.36], [0.62, -0.05, 0.36])
    trim.box([-0.56, -0.12, 0.98], [0.56, 0.02, 1.07])      # rear diffuser
    trim.box([-0.38, 0.29, 0.86], [-0.32, 0.46, 0.94])      # spoiler struts
    trim.box([0.32, 0.29, 0.86], [0.38, 0.46, 0.94])
    trim.box([-0.64, 0.45, 0.80], [0.64, 0.50, 1.04])       # wing
    trim.box([-0.66, 0.36, 0.80], [-0.62, 0.52, 1.04])      # wing end plates
    trim.box([0.62, 0.36, 0.80], [0.66, 0.52, 1.04])
    trim.write("CarTrim")


# ---- Ball: panelled sphere -----------------------------------------------------------

def write_ball(radius=0.506, gap=0.93):
    phi = (1 + 5 ** 0.5) / 2
    ico = [normalize(v) for v in [(-1, phi, 0), (1, phi, 0), (-1, -phi, 0), (1, -phi, 0), (0, -1, phi), (0, 1, phi),
                                  (0, -1, -phi), (0, 1, -phi), (phi, 0, -1), (phi, 0, 1), (-phi, 0, -1), (-phi, 0, 1)]]
    edge = min(math.dist(ico[0], v) for v in ico[1:])
    neighbours = [[j for j in range(12) if j != i and math.dist(ico[i], ico[j]) < edge*1.01] for i in range(12)]
    tris = sorted({tuple(sorted((i, j, k))) for i in range(12) for j in neighbours[i] for k in neighbours[i]
                   if j < k and k in neighbours[j]})
    lerp = lambda a, b, t: [a[i]+(b[i]-a[i])*t for i in range(3)]

    def around(points, axis):
        # Orders polygon corners around their centre, counterclockwise seen from outside.
        u = normalize(cross(axis, [0.3, 0.9, 0.1] if abs(axis[1]) < 0.9 else [1, 0, 0]))
        v = cross(axis, u)
        return sorted(points, key=lambda p: math.atan2(dot(p, v), dot(p, u)))

    pentagons = [around([lerp(ico[i], ico[j], 1/3) for j in neighbours[i]], ico[i]) for i in range(12)]
    hexagons = []
    for a, b, c in tris:
        centre = normalize(add(add(ico[a], ico[b]), ico[c]))
        pts = [lerp(ico[x], ico[y], t) for x, y in ((a, b), (b, c), (c, a)) for t in (1/3, 2/3)]
        hexagons.append(around(pts, centre))

    def panel_mesh(name, polygons):
        vertices, faces = [], []
        for poly in polygons:
            centre = [sum(p[i] for p in poly)/len(poly) for i in range(3)]
            shrunk = [lerp(centre, p, gap) for p in poly]
            # Fan, then split each triangle in four so the panel bulges with the sphere.
            for i in range(len(shrunk)):
                a, b, c = centre, shrunk[i], shrunk[(i+1) % len(shrunk)]
                ab, bc, ca = lerp(a, b, .5), lerp(b, c, .5), lerp(c, a, .5)
                for tri in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)):
                    start = len(vertices)
                    vertices += [scale(normalize(p), radius) for p in tri]
                    faces.append((start, start+1, start+2))
        normals = [normalize(v) for v in vertices]
        # Make every triangle face outward.
        faces = [f if dot(cross(sub(vertices[f[1]], vertices[f[0]]), sub(vertices[f[2]], vertices[f[0]])), vertices[f[0]]) > 0
                 else (f[0], f[2], f[1]) for f in faces]
        write_glb(name, vertices, normals, faces)

    panel_mesh("BallPanels", hexagons)
    panel_mesh("BallAccents", pentagons)


# ---- Materials -----------------------------------------------------------------------

LIT = "engine://builtin/shadergraph/default-lit"

MATERIALS = {
    "FieldBlue": dict(color="0.05,0.19,0.2,1", roughness=0.78),
    "FieldOrange": dict(color="0.2,0.11,0.045,1", roughness=0.78),
    # Same surface as the halves, with their own UvScale for the smaller cube (textures are set in the files).
    "GoalFloorBlue": dict(color="0.05,0.19,0.2,1", roughness=0.78),
    "GoalFloorOrange": dict(color="0.2,0.11,0.045,1", roughness=0.78),
    "FieldLines": dict(color="0.92,0.95,1,1", roughness=0.6, emission="0.55,0.6,0.7", shadow=False),
    "TrimBlue": dict(color="0.1,0.45,1,1", roughness=0.4, emission="0.35,1.6,5"),
    "TrimOrange": dict(color="1,0.42,0.08,1", roughness=0.4, emission="5,1.7,0.25"),
    "GoalGlassBlue": dict(color="0.12,0.36,0.9,0.3", roughness=0.08, glass=True, attenuation="0.45,0.65,1"),
    "GoalGlassOrange": dict(color="0.95,0.4,0.12,0.3", roughness=0.08, glass=True, attenuation="1,0.7,0.45"),
    "CarPaintBlue": dict(color="0.03,0.22,0.85,1", metallic=0.55, roughness=0.22),
    "CarPaintOrange": dict(color="0.95,0.3,0.03,1", metallic=0.55, roughness=0.22),
    "CarGlass": dict(color="0.03,0.04,0.06,1", metallic=0.7, roughness=0.06),
    "CarTrim": dict(color="0.05,0.055,0.06,1", metallic=0.3, roughness=0.5),
    "Exhaust": dict(color="0.12,0.12,0.13,1", metallic=0.9, roughness=0.3, emission="0.25,0.08,0.02"),
    "Rim": dict(color="0.62,0.64,0.68,1", metallic=1.0, roughness=0.25),
    "BallCore": dict(color="0.05,0.06,0.08,1", metallic=0.2, roughness=0.5),
    "BallPanels": dict(color="0.86,0.88,0.92,1", metallic=0.1, roughness=0.35),
    "BallAccents": dict(color="0.2,0.85,1,1", metallic=0.1, roughness=0.3, emission="0.25,1.1,1.6"),
    "BallMarker": dict(color="1,1,1,0.2", roughness=1.0, emission="0.18,0.2,0.24", blend=True, shadow=False),
    # Set dressing: shadowless so the scenery never darkens the pitch.
    "StandConcrete": dict(color="0.2,0.21,0.24,1", roughness=0.85, shadow=False),
    "StandSeatsBlue": dict(color="0.04,0.16,0.5,1", roughness=0.55, shadow=False),
    "StandSeatsOrange": dict(color="0.62,0.2,0.03,1", roughness=0.55, shadow=False),
    "CrowdLight": dict(color="0.72,0.72,0.74,1", roughness=0.9, shadow=False),
    "CrowdDark": dict(color="0.06,0.07,0.09,1", roughness=0.9, shadow=False),
    "CrowdBlue": dict(color="0.1,0.32,0.95,1", roughness=0.8, emission="0.02,0.06,0.2", shadow=False),
    "CrowdOrange": dict(color="1,0.4,0.06,1", roughness=0.8, emission="0.2,0.07,0.01", shadow=False),
    "RoofSteel": dict(color="0.14,0.15,0.17,1", metallic=0.6, roughness=0.55),
    "FloodLamp": dict(color="1,1,1,1", roughness=0.3, emission="9,8.8,8", shadow=False),
    "BigScreen": dict(color="0.02,0.025,0.035,1", metallic=0.2, roughness=0.15, emission="0.05,0.12,0.22", shadow=False),
    "Plaza": dict(color="0.03,0.034,0.04,1", roughness=0.95, shadow=False),
    "Paving": dict(color="0.13,0.13,0.14,1", roughness=0.8, shadow=False),
    "Skyline": dict(color="0.06,0.07,0.09,1", metallic=0.3, roughness=0.6, shadow=False),
    "SkylineWindows": dict(color="1,0.85,0.6,1", roughness=0.5, emission="1.6,1.2,0.7", shadow=False),
}


def ensure_materials():
    folder = ASSETS / "Materials"
    for name, m in MATERIALS.items():
        path = folder / f"{name}.plutomaterial"
        if path.exists():
            continue
        glass = m.get("glass", False)
        lines = [f"Color={m['color']}",
                 f"SurfaceType={'Glass' if glass else 'Standard'}",
                 f"AlphaMode={'Blend' if glass or m.get('blend') else 'Opaque'}",
                 f"CastsShadow={'true' if m.get('shadow', not glass) else 'false'}",
                 f"TwoSided={'true' if glass else 'false'}",
                 f"Metallic={m.get('metallic', 0)}",
                 f"Roughness={m['roughness']}",
                 f"Emission={m.get('emission', '0,0,0')}"]
        if glass:
            lines += ["Transmission=0.8", "Ior=1.5", "Thickness=0.5", f"AttenuationColor={m['attenuation']}", "AttenuationDistance=1"]
        lines.append(f"ShaderGraph={LIT}")
        path.write_text("\n".join(lines) + "\n", newline="\n")


# ---- Scene entities ------------------------------------------------------------------

CUBE, CYLINDER, SPHERE = "engine://builtin/mesh/cube", "engine://builtin/mesh/cylinder", "engine://builtin/mesh/sphere"
vec = lambda value: ",".join(f"{v:.6f}" for v in value)


class Entities:
    def __init__(self, first_id):
        self.next_id = first_id
        self.text = ""

    def add(self, name, position, scale=(1, 1, 1), rotation=(0, 0, 0), parent=0, tags=(), components=()):
        index = self.next_id
        self.next_id += 1
        all_tags = (GENERATED_TAG,) + tuple(tags)
        self.text += f"ENTITY\t{index}\t{parent}\t1\t{name}\t{vec(position)}\t{vec(rotation)}\t{vec(scale)}\n"
        self.text += f"TAGS\t{index}\t{len(all_tags)}\t" + "\t".join(all_tags) + "\n"
        for component in components:
            self.text += component(index)
        return index


def mesh(model, material, static=True, visible=True, lightmap_uvs=False, lightmap_scale=1.0):
    """lightmap_uvs generates lightmap UVs for a static glb so the lighting bake can include it.
    lightmap_scale is texel density relative to the scene's (0: baked as an occluder only, lit by the ambient volume)."""
    def write(index):
        return "\n".join([
            f"COMPONENT\t{index}\tMeshComponent\t1", f"PROPERTY\tStatic\t4\t{'true' if static else 'false'}\t0",
            f"PROPERTY\tVisible\t4\t{'true' if visible else 'false'}\t0", "PROPERTY\tSubmeshIndex\t1\t-1\t0",
            f"PROPERTY\tModelAssetId\t2\t{model}\t0", "PROPERTY\tModelObjectId\t2\t0\t0",
            f"PROPERTY\tMeshAssetReference\t2\t{model}\t0",
            *(["PROPERTY\tGenerateLightmapUvs\t4\ttrue\t0"] if lightmap_uvs else []),
            *([f"PROPERTY\tLightmap Scale\t0\t{lightmap_scale:f}\t0"] if lightmap_scale != 1.0 else []),
            f"PROPERTY\tMaterialSlots.0.MaterialAsset\t2\tproject://Materials/{material}.plutomaterial\t0", "END_COMPONENT"]) + "\n"
    return write


def collider(shape):
    shapes = {"Box": 0, "Mesh": 4}
    def write(index):
        return "\n".join([
            f"COMPONENT\t{index}\tColliderComponent\t1",
            f"PROPERTY\tShape\t6\t{shapes[shape]}\t5\tBox\tSphere\tCapsule\tTerrain\tMesh",
            "PROPERTY\tSize\t3\t1,1,1\t0", "END_COMPONENT"]) + "\n"
    return write


def script(name, **fields):
    types = {bool: 4, int: 1, float: 0, str: 2}
    def write(index):
        lines = [f"COMPONENT\t{index}\tScriptComponent\t1", f"PROPERTY\tSource\t2\tRocketLeg.Scripts.{name}\t0"]
        for key, value in fields.items():
            text = ("true" if value else "false") if isinstance(value, bool) else f"{value:.6f}" if isinstance(value, float) else str(value)
            lines.append(f"PROPERTY\t{key}\t{types[type(value)]}\t{text}\t0")
        return "\n".join(lines + ["END_COMPONENT"]) + "\n"
    return write


def point_light(colour, intensity):
    def write(index):
        return "\n".join([
            f"COMPONENT\t{index}\tLightComponent\t1", f"PROPERTY\tColor\t3\t{vec(colour)}\t0",
            f"PROPERTY\tIntensity\t0\t{intensity:.6f}\t0", "PROPERTY\tCastsShadows\t4\tfalse\t0",
            "PROPERTY\tLightType\t6\t0\t3\tPoint\tDirectional\tSpot", "PROPERTY\tStatic\t4\tfalse\t0", "END_COMPONENT"]) + "\n"
    return write


def particles(asset):
    def write(index):
        return (f"COMPONENT\t{index}\tParticleSystemComponent\t1\n"
                f"PROPERTY\tParticleSystemAsset\t2\tproject://Effects/{asset}.plutoparticles\t0\nEND_COMPONENT\n")
    return write


# Boost pads: big pads fill the tank, small pads add a little. Blue half only; mirrored.
BIG_PADS = [(-54, -35), (-54, 35), (0, -37)]
SMALL_PADS = [(-52, 0), (-40, -15), (-40, 15), (-26, -27), (-26, 27), (-26, 0), (-11, -14), (-11, 14), (-14, -36),
              (-14, 36), (-46, -26), (-46, 26)]
BIG_PADS = [(round(x*LAYOUT_SCALE_X, 2), round(z*LAYOUT_SCALE_Z, 2)) for x, z in BIG_PADS]
SMALL_PADS = [(round(x*LAYOUT_SCALE_X, 2), round(z*LAYOUT_SCALE_Z, 2)) for x, z in SMALL_PADS]


# ---- Pitch grass: engine Detail Grass on flat ground, one field per half -------------------
# Each half's DetailGrassComponent grows over a flat area the size of its floor cube (no terrain),
# masked by Textures/PitchGrass<Team>.png: white inside the rounded floor, black on the field lines
# and boost pads so they stay readable. The parent's PitchGrassSetting script turns it on and off
# with the PITCH GRASS graphics setting.

GRASS_MASK_TEXEL = 0.1      # metres per mask texel
GRASS_TAG = "pitch-grass"
GRASS_TEAMS = {  # healthy and dry linear albedo, close to each half's tinted turf texture
    "Blue": ((0.07, 0.17, 0.055), (0.1, 0.17, 0.05)),
    "Orange": ((0.11, 0.17, 0.04), (0.15, 0.17, 0.04)),
}


def write_png_gray(path, width, height, rows):
    import zlib
    raw = b"".join(b"\x00" + bytes(row) for row in rows)
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    path.write_bytes(png)


def write_grass_masks():
    """Textures/PitchGrass{Blue,Orange}.png over each half's floor (u along +x, v along +z): 255 grows."""
    half_w, half_l = FLOOR_HALF_WIDTH, FLOOR_HALF_LENGTH
    cx, cz, r = half_l - CORNER_RADIUS, half_w - CORNER_RADIUS, CORNER_RADIUS
    box_half, line_w, margin = GOAL_HALF_WIDTH + 6, 0.3, 0.08
    pads = [(x, z, 1.3 + 0.25) for x, z in mirrored(BIG_PADS)] + [(x, z, 0.65 + 0.2) for x, z in mirrored(SMALL_PADS)]
    columns, rows = round(half_l / GRASS_MASK_TEXEL), round(2 * half_w / GRASS_MASK_TEXEL)

    def floor_distance(x, z):
        """Signed distance to the rounded floor edge (negative inside)."""
        qx, qz = abs(x) - cx, abs(z) - cz
        outside = math.hypot(max(qx, 0.0), max(qz, 0.0))
        return outside + min(max(qx, qz), 0.0) - r

    def bare(x, z):
        """Distance outside the nearest line or pad (negative on it)."""
        d = 1e9
        ax, az = abs(x), abs(z)
        fd = floor_distance(x, z)
        d = min(d, max(fd + 0.9, -0.6 - fd))                            # boundary line
        d = min(d, ax - 0.15)                                            # halfway line
        radius = math.hypot(x, z)
        d = min(d, max(11.6 - radius, radius - 12.0), radius - 0.45)     # centre circle and spot
        if ax > half_l - 12 - line_w:
            edge, depth = half_l - 0.4, half_l - 12
            in_x = max(depth - ax, ax - edge)
            d = min(d, max(in_x, abs(az - box_half) - line_w / 2))       # goal box sides
            d = min(d, max(abs(ax - depth) - line_w / 2, az - box_half))  # goal box front
        for px, pz, pr in pads:
            if abs(x - px) < pr + 1 and abs(z - pz) < pr + 1:
                d = min(d, math.hypot(x - px, z - pz) - pr)
        return d

    # Coverage of a texel by the region where `distance` > 0 (antialiased over one texel).
    smooth = lambda distance: max(0.0, min(1.0, 0.5 + distance / GRASS_MASK_TEXEL))
    folder = ASSETS / "Textures"
    for team, sign in (("Blue", -1), ("Orange", 1)):
        image = []
        for j in range(rows):
            z = -half_w + (j + 0.5) * GRASS_MASK_TEXEL
            row = []
            for i in range(columns):
                x = (i + 0.5) * GRASS_MASK_TEXEL - half_l if sign < 0 else (i + 0.5) * GRASS_MASK_TEXEL
                grows = smooth(-(floor_distance(x, z) + 0.35)) * smooth(bare(x, z) - margin)
                row.append(int(round(255 * grows)))
            image.append(row)
        path = folder / f"PitchGrass{team}.png"
        write_png_gray(path, columns, rows, image)
        meta = path.with_name(path.name + ".plutometa")
        if not meta.exists():
            import secrets
            meta.write_text(f"PLUTOASSET\t1\nID\t{secrets.token_hex(16)}\nIMPORTER_VERSION\t1\n", newline="\n")


def detail_grass(area, mask, colour, dry, seed):
    """A DetailGrassComponent growing a short lawn over a flat `area` (x, z metres), masked by a texture.
    Tuned for an iGPU: 10-blade clumps at 16/m2 out to 40 m cost ~1.4 ms on a Vega 8 (the Lawn preset, 24 blades
    at 40/m2 to 55 m, cost 21 ms)."""
    rgb = lambda c: ",".join(f"{v:.4f}" for v in c) + ",1.0"
    layer = [("Name", 2, "Pitch"), ("Enabled", 4, "true"), ("DensityLayer", 2, ""), ("Material", 2, ""),
             ("Density", 0, "16"), ("WeightThreshold", 0, "0.5"), ("MaxSlope", 0, "45"), ("Altitude", 7, "-10000,10000"),
             ("AltitudeFade", 0, "4"), ("GrowUnderWater", 4, "true"), ("ShoreMargin", 0, "0.05"), ("Clustering", 0, "0"),
             ("Height", 7, "0.05,0.1"), ("Width", 7, "0.9,1.2"), ("AlignToGround", 0, "0.6"), ("Seed", 1, str(seed)),
             ("FullDensityDistance", 0, "6"), ("DensityFalloff", 0, "2.5"), ("DrawDistance", 0, "40"),
             ("WidthCompensation", 0, "2.5"), ("LodDistances", 7, "6,14"), ("Color", 5, rgb(colour)), ("DryColor", 5, rgb(dry)),
             ("DryAmount", 0, "0.15"), ("PatchSize", 0, "6"), ("ColorJitter", 0, "0.12"), ("GroundTint", 0, "0.35"),
             ("RootOcclusion", 0, "0.4"), ("NormalBend", 0, "0.75"), ("Roughness", 0, "0.55"), ("Translucency", 0, "0.4"),
             ("Wind", 4, "false"), ("WindStiffness", 0, "0.3"), ("WindFlutter", 0, "0.2"), ("Blades", 1, "10"),
             ("ClumpRadius", 0, "0.14"), ("BladeWidth", 0, "0.01"), ("MinBladeHeight", 0, "0.5"), ("Lean", 0, "0.2"),
             ("Curvature", 0, "0.3"), ("ShapeSeed", 1, str(seed))]
    def write(index):
        lines = [f"COMPONENT\t{index}\tDetailGrassComponent\t1", "PROPERTY\tLayerCount\t1\t1\t0",
                 f"PROPERTY\tAreaSize\t7\t{area[0]:.6f},{area[1]:.6f}\t0", f"PROPERTY\tAreaMask\t2\t{mask}\t0"]
        lines += [f"PROPERTY\tLayer.0.{name}\t{kind}\t{value}\t0" for name, kind, value in layer]
        return "\n".join(lines + ["END_COMPONENT"]) + "\n"
    return write


def pitch_grass_entities(e):
    group = e.add("Pitch Grass", (0, 0, 0), tags=(GRASS_TAG,), components=(script("PitchGrassSetting"),))
    for (team, (colour, dry)), sign, seed in zip(GRASS_TEAMS.items(), (-1, 1), (11, 23)):
        e.add(f"{team} Pitch Grass", (sign * FLOOR_HALF_LENGTH / 2, 0, 0), parent=group, tags=(GRASS_TAG,),
              components=(detail_grass((FLOOR_HALF_LENGTH, 2 * FLOOR_HALF_WIDTH), f"project://Textures/PitchGrass{team}.png",
                                       colour, dry, seed),))


def replace_pitch_grass():
    """Swaps only the pitch-grass entities in Main.plutoscene, leaving everything else as it is."""
    scene_path = ASSETS / "Scenes/Main.plutoscene"
    blocks = re.split(r"(?=^ENTITY\t)", scene_path.read_text(), flags=re.M)
    kept = [b for b in blocks[1:] if not re.search(rf"^TAGS\t\d+\t\d+\t.*\b{GRASS_TAG}\b", b, flags=re.M)]
    e = Entities(max(int(b.split("\t", 2)[1]) for b in kept) + 1)
    pitch_grass_entities(e)
    scene_path.write_text(blocks[0] + "".join(kept) + e.text, newline="\n")


def mirrored(points):
    seen, result = set(), []
    for x, z in points + [(-x, -z) for x, z in points]:
        if (x, z) not in seen:
            seen.add((x, z))
            result.append((x, z))
    return result


def stadium_entities(e):
    # The collider stays a single box; two visible halves give each team its colour.
    length, width = 2*FLOOR_HALF_LENGTH, 2*FLOOR_HALF_WIDTH
    e.add("Arena Floor", (0, -0.25, 0), (length, 0.5, width), tags=("ground",),
          components=(collider("Box"), mesh(CUBE, "FieldBlue", visible=False)))
    e.add("Blue Half", (-FLOOR_HALF_LENGTH/2, -0.25, 0), (FLOOR_HALF_LENGTH, 0.5, width), components=(mesh(CUBE, "FieldBlue"),))
    e.add("Orange Half", (FLOOR_HALF_LENGTH/2, -0.25, 0), (FLOOR_HALF_LENGTH, 0.5, width), components=(mesh(CUBE, "FieldOrange"),))
    # Banks, lines and trims are imported models with "Generate lightmap UVs" set in their import settings
    # (Models/*.glb.plutometa MODEL_OPTIONS 32). They bake at half density to leave the atlas to the pitch; they
    # must be lightmapped (not scale 0) to receive the roof's baked shadow under shadowmask.
    e.add("Field Lines", (0, 0, 0), components=(mesh("project://Models/FieldLines.glb", "FieldLines", lightmap_scale=0.5),))
    e.add("Concave Lower Banks", (0, 0, 0), tags=("ground",), components=(collider("Mesh"), mesh("project://Models/ArenaBanks.glb", "Wall", lightmap_scale=0.5)))
    e.add("Translucent Walls and Ceiling", (0, 0, 0), tags=("ground",),
          components=(collider("Mesh"), mesh("project://Models/ArenaShell.glb", "StadiumGlass")))
    # A solid slab over the thin roof mesh: a car leaving the roof curve at top
    # speed could otherwise tunnel through it in one physics step.
    e.add("Roof Slab", (0, CEILING + 1, 0), (length + 24, 2, width + 24), tags=("ground",),
          components=(collider("Box"), mesh(CUBE, "StadiumGlass", visible=False)))
    e.add("Blue Wall Trim", (0, 0, 0), components=(mesh("project://Models/ArenaTrimBlue.glb", "TrimBlue", lightmap_scale=0.5),))
    e.add("Orange Wall Trim", (0, 0, 0), components=(mesh("project://Models/ArenaTrimOrange.glb", "TrimOrange", lightmap_scale=0.5),))

    # Plates closing the sides of the bank cut-outs in front of both goals.
    e.add("Goal Cheeks", (0, 0, 0), tags=("ground",), components=(collider("Mesh"), mesh("project://Models/GoalCheeks.glb", "Wall", lightmap_uvs=True)))
    for sign, team in [(-1, "Blue"), (1, "Orange")]:
        glass = "GoalGlass" + team
        # The goal floor starts under the bank cut-out in front of the mouth. The
        # net (sides, roof, back) starts at the wall plane, so the mouth sits flush
        # in the end wall; GoalFrame outlines it without standing proud.
        start, mouth, back = FLOOR_HALF_LENGTH - 1, GOAL_LINE, GOAL_LINE + GOAL_DEPTH
        half_w, h = GOAL_HALF_WIDTH, GOAL_HEIGHT
        net = back + 0.5 - mouth
        for name, pos, size, material in [
            ("Goal Floor", (sign*(start+back)/2, -0.25, 0), (back-start, 0.5, 2*half_w), "GoalFloor" + team),
            ("Goal Back", (sign*(back+0.25), h/2, 0), (0.5, h, 2*half_w+0.5), glass),
            ("Goal North", (sign*(mouth+net/2), h/2, -half_w-0.25), (net, h, 0.5), glass),
            ("Goal South", (sign*(mouth+net/2), h/2, half_w+0.25), (net, h, 0.5), glass),
            ("Goal Roof", (sign*(mouth+net/2), h+0.25, 0), (net, 0.5, 2*half_w+0.5), glass),
        ]:
            e.add(f"{team} {name}", pos, size, tags=("ground", team.lower()), components=(collider("Box"), mesh(CUBE, material)))
        e.add(f"{team} Goal Frame", (0, 0, 0), components=(mesh(f"project://Models/GoalFrame{team}.glb", "Trim" + team, lightmap_uvs=True),))
        colour = (0.25, 0.55, 1.0) if team == "Blue" else (1.0, 0.5, 0.15)
        e.add(f"{team} Goal Light", (sign*(GOAL_LINE+GOAL_DEPTH/2), h/2, 0), components=(point_light(colour, 90.0),))

    for x, z in mirrored(BIG_PADS):
        pad = e.add("Big Boost Pad", (x, 0.06, z), (2.6, 0.12, 2.6), tags=("boost-pad",),
                    components=(mesh(CYLINDER, "BoostPad"), script("BoostPad", big=True)))
        # Children inherit the pad's flat scale; undo it so the orb stays round.
        e.add("Orb", (0, 8.5, 0), (0.42, 9.0, 0.42), parent=pad, components=(mesh(SPHERE, "BoostPad", static=False),))
    for x, z in mirrored(SMALL_PADS):
        e.add("Small Boost Pad", (x, 0.04, z), (1.3, 0.08, 1.3), tags=("boost-pad",),
              components=(mesh(CYLINDER, "BoostPad"), script("BoostPad", big=False)))


def car_rig(e, car_id, team, chassis_scale=(1.2, 0.4, 2.0)):
    """Visual children for a car. The root cancels the chassis scale so children are in metres."""
    root = e.add("Visual Root", (0, 0, 0), tuple(1/s for s in chassis_scale), parent=car_id)
    paint = "CarPaint" + team
    e.add("Body", (0, 0, 0), parent=root, components=(mesh("project://Models/CarBody.glb", paint, static=False),))
    e.add("Glass", (0, 0, 0), parent=root, components=(mesh("project://Models/CarGlass.glb", "CarGlass", static=False),))
    e.add("Trim", (0, 0, 0), parent=root, components=(mesh("project://Models/CarTrim.glb", "CarTrim", static=False),))
    e.add("Exhaust", (0, 0.06, 1.05), (0.2, 0.12, 0.2), (90, 0, 0), parent=root, components=(mesh(CYLINDER, "Exhaust", static=False),))
    # Particle cones emit along local +Y; tip them to point out of the tail (+Z).
    e.add("Boost Flame", (0, 0.06, 1.12), rotation=(90, 0, 0), parent=root, components=(particles("BoostFlame"),))
    e.add("Supersonic Trail", (0, 0.12, 1.0), rotation=(90, 0, 0), parent=root, components=(particles("SupersonicTrail"),))
    for name, x, z in [("Wheel FL", -0.56, -0.72), ("Wheel FR", 0.56, -0.72), ("Wheel RL", -0.56, 0.72), ("Wheel RR", 0.56, 0.72)]:
        wheel = e.add(name, (x, -0.02, z), (0.64, 0.32, 0.64), (0, 0, 90), parent=root, components=(mesh(CYLINDER, "Tyre", static=False),))
        # Slightly wider than the tyre so the hub face shows on both sides.
        e.add("Rim", (0, 0, 0), (0.6, 1.04, 0.6), parent=wheel, components=(mesh(CYLINDER, "Rim", static=False),))


def ball_rig(e, ball_id):
    # Everything drawn hangs off Visual Root, so a network client can ease the ball's corrections out of view.
    root = e.add("Visual Root", (0, 0, 0), parent=ball_id, components=(mesh(SPHERE, "BallCore", static=False),))
    e.add("Ball Panels", (0, 0, 0), parent=root, components=(mesh("project://Models/BallPanels.glb", "BallPanels", static=False),))
    e.add("Ball Accents", (0, 0, 0), parent=root, components=(mesh("project://Models/BallAccents.glb", "BallAccents", static=False),))


def effect_entities(e):
    e.add("Ball Marker", (0, 0.02, 0), (2.4, 0.01, 2.4), components=(mesh(CYLINDER, "BallMarker", static=False), script("BallMarker")))
    explosion = e.add("Goal Explosion", (0, -50, 0), components=(particles("GoalExplosion"), script("GoalExplosion")))
    e.add("Flash", (0, 0, 0), parent=explosion, components=(point_light((1, 1, 1), 0.0),))
    e.add("Demolition Effect", (0, -50, 0), components=(particles("DemolitionBurst"),))


def is_generated(block, index, parent):
    first = block.splitlines()
    tags = next((line.split("\t")[3:] for line in first[1:3] if line.startswith("TAGS\t")), [])
    if GENERATED_TAG in tags:
        return True
    # Entities made by earlier versions of this script, before the tag existed.
    return (index < 20 and parent == 0) or (100 <= index < 200 and parent == 0) or index in (21, 23) or 200 <= index <= 207


def main():
    b = BANK_RADIUS
    lower = [ring(b*math.sin(i*math.pi/64), b*(1-math.cos(i*math.pi/64))) for i in range(33)]
    # The goal-height row lets the mouth be cut exactly.
    upper = [ring(b, b), ring(b, GOAL_HEIGHT), ring(b, WALL_TOP)]
    upper += [ring(b*math.cos(i*math.pi/64), WALL_TOP+b*math.sin(i*math.pi/64)) for i in range(1, 33)]
    write_stadium_mesh("ArenaBanks", lower)
    write_stadium_mesh("ArenaShell", upper, ceiling=True)
    write_trims()
    write_goal_cheeks()
    write_goal_frames()
    write_set_dressing()
    write_field_lines()
    write_car()
    write_ball()
    write_grass_masks()
    ensure_materials()
    # --meshes-only leaves the scene (and any hand organisation of it) alone;
    # --set-dressing / --pitch-grass replace only those entities.
    if "--set-dressing" in sys.argv or "--pitch-grass" in sys.argv:
        if "--set-dressing" in sys.argv:
            replace_set_dressing()
        if "--pitch-grass" in sys.argv:
            replace_pitch_grass()
    elif "--meshes-only" not in sys.argv:
        write_scene()
    register_assets()


def write_scene():
    scene_path = ASSETS / "Scenes/Main.plutoscene"
    blocks = re.split(r"(?=^ENTITY\t)", scene_path.read_text(), flags=re.M)
    retained, names = [], {}
    for block in blocks[1:]:
        fields = block.splitlines()[0].split("\t")
        index, parent = int(fields[1]), int(fields[2])
        if is_generated(block, index, parent):
            continue
        names[fields[4]] = index
        retained.append(block)

    e = Entities(1000)
    stadium_entities(e)
    set_dressing_entities(e)
    pitch_grass_entities(e)
    effect_entities(e)
    for car, team in [("Blue Car", "Blue"), ("Orange Car", "Orange")]:
        if car in names:
            car_rig(e, names[car], team)
    if "Ball" in names:
        ball_rig(e, names["Ball"])
    # Generated entities come first so retained children can reference retained parents.
    scene_path.write_text("SCENE\t1\n" + e.text + "".join(retained), newline="\n")


def register_assets():
    project = ROOT / "RocketLeg.plutoproject"
    lines = project.read_text().splitlines()
    known = set()
    for i, line in enumerate(lines):
        parts = line.split("\t")
        if len(parts) == 4 and parts[0] == "ASSET" and parts[1].startswith("project://"):
            relative = parts[1][10:]
            known.add(relative)
            asset = ASSETS / relative
            if asset.is_file():
                parts[2] = str(asset.stat().st_size)
                lines[i] = "\t".join(parts)
    kinds = {".glb": "Model", ".plutomaterial": "Material", ".png": "Texture", ".jpg": "Texture"}
    for folder in ("Models", "Materials", "Textures", "Textures/Surfaces"):
        for asset in sorted((ASSETS / folder).iterdir()):
            relative = f"{folder}/{asset.name}"
            if asset.suffix in kinds and relative not in known:
                lines.append(f"ASSET\tproject://{relative}\t{asset.stat().st_size}\t{kinds[asset.suffix]}")
    project.write_text("\n".join(lines) + "\n", newline="\n")


if __name__ == "__main__":
    main()
