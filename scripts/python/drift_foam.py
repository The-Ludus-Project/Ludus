"""Read River Mouth uploads and reconstruct the water immediately before the river markings."""

import math
from dataclasses import dataclass
from functools import lru_cache
from struct import Struct

# Thanks to the Ludus-Sandbox authors for the packing, quadratic reconstruction
# and pigment/opacity equations in src/game/game_render.cpp and shaders/ocean.slang
# (surfaceAt through the foam blend). Evaluate in linear luminance at host precision.
# https://github.com/Alegruz/Ludus-Sandbox/tree/09f3d0b35781ab37f5eed247b176e88d4d73132b
UPLOAD = Struct('<4084f')
FRAMES = 120
WIDTH, HEIGHT = 32, 40
LEFT, TOP = 348, 246
FLOW, SURFACE = 768 // 4, 3840 // 4


@dataclass(frozen=True, slots=True)
class Sample:
    water: float
    ink: float
    paint: float
    coverage: float
    slope_x: float
    slope_y: float

    @property
    def ordinary(self):
        return mix(self.water, self.ink, self.paint)


def read_frames(data):
    if len(data) != FRAMES * UPLOAD.size:
        raise ValueError('Recapture all 120 River Mouth frames with tools/drift-foam/capture.cpp')
    for index, frame in enumerate(UPLOAD.iter_unpack(data)):
        if not (all(map(math.isfinite, frame)) and frame[:2] == (640, 360)
                and frame[3] == 60 and frame[8] == 18 and frame[10] == 0
                and abs(frame[11] - .35) < 1e-6 and frame[14] == 0 and -42 < frame[15] < -38
                and all(0 < v <= 1 for v in frame[32:35]) and frame[108:110] == (22, 72)
                and frame[188:190] == (16, 24) and abs(frame[16] * 60 - (301 + index)) < .001
                and all(v.is_integer() and 0 <= v < 2**24 for v in frame[FLOW:SURFACE + 48*64])):
            raise ValueError(f'Unexpected River Mouth upload at frame {index}, check game revision and tick order')
        yield frame


def mix(a, b, t):
    return a + (b - a) * t


def smooth(a, b, value):
    t = max(0., min(1., (value - a) / (b - a)))
    return t*t*(3 - 2*t)


@lru_cache(maxsize=4096)
def grain(x, y):
    x, y = (x * 123.34) % 1, (y * 456.21) % 1
    shift = x*(x + 45.32) + y*(y + 45.32)
    return ((x + shift) * (y + shift)) % 1


def noise(x, y):
    i, j = math.floor(x), math.floor(y)
    u, v = smooth(0, 1, x-i), smooth(0, 1, y-j)
    return mix(mix(grain(i, j), grain(i+1, j), u), mix(grain(i, j+1), grain(i+1, j+1), u), v)


def broad(x, y):
    return mix(noise(x, y), noise(2.03*x + 7.1, 2.03*y + 7.1), .35)


def quadratic(position, spacing):
    center = math.floor(position / spacing)
    t = position / spacing - center - .5
    return ((center-1, .5*(.5-t)**2, (t-.5)/spacing),
            (center, .75-t*t, -2*t/spacing),
            (center+1, .5*(.5+t)**2, (t+.5)/spacing))


def surface(frame, x, y):
    # Only the interior patch is sampled. Decode before filtering.
    height = foam = sx = sy = 0.
    columns = quadratic(x+22, 44/48)
    for j, wy, dy in quadratic(y+72, 144/64):
        for i, wx, dx in columns:
            code = int(frame[SURFACE + j*48 + i])
            h = ((code & 65535)-32768) * 6/32767
            height += h*wx*wy
            sx += h*dx*wy
            sy += h*wx*dy
            foam += (code >> 16)*wx*wy/255
    return height, foam, sx, sy


def material_position(frame, x, y):
    u, v = (x+22)*16/44 - .5, (y+72)*24/144 - .5
    for j in (math.floor(v), math.floor(v)+1):
        for i in (math.floor(u), math.floor(u)+1):
            code = int(frame[FLOW + 2*(16*j+i) + 1])
            weight = (1-abs(u-i)) * (1-abs(v-j)) * 12/127
            x -= (((code >> 8) & 255)-128) * weight
            y -= ((code >> 16)-128) * weight
    return x, y


def luminance(r, g, b):
    return .2126*r + .7152*g + .0722*b


def patch(frame, control=None):
    deep, mid, shallow, tint = (luminance(*frame[i:i+3]) for i in (20, 24, 28, 32))
    pitch = frame[3]/frame[1]
    scale = 1.6*frame[8]
    edge = max(.002, .35*pitch/scale)
    for row in range(TOP, TOP+HEIGHT):
        for column in range(LEFT, LEFT+WIDTH):
            x = frame[14] + (column+.5-frame[0]/2)*pitch
            y = frame[15] + (frame[1]/2-row-.5)*pitch
            h, foam, sx, sy = surface(frame, x, y)
            if control is not None:
                radius = math.hypot(column+.5-LEFT-WIDTH/2, row+.5-TOP-HEIGHT/2)
                foam = control if radius < 14 else 0.
            u, v = material_position(frame, x, y)
            a, b = u-frame[6], v-frame[7]
            p, q = a/scale, b/scale
            p, q = (p + 1.4*(noise(p+4.2, q+7.1)-.5), q + 1.4*(noise(p+9.3, q+2.8)-.5))
            pigment = noise(1.5*u, 1.5*v)
            wash = mix(broad(p, q), broad(2.3*p+3.4, 2.3*q+8.1), .2) + (pigment-.5)*.055
            level = wash + .14*h
            water = mix(deep, mid, smooth(.38-edge, .38+edge, level))
            water = mix(water, shallow, smooth(.56-edge, .56+edge, level))
            diffuse = max(0., (.27*sx-.32*sy+.9)/(math.hypot(sx, sy, 1)*math.hypot(.27, .32, .9)))
            paper = grain(column, row)
            water *= (.82+.20*diffuse)*(.89+.16*pigment+.06*paper)
            water += luminance(.05, .13, .15)*.55*smooth(.03, .32, h)
            breakup = broad(2*a/frame[8], 2*b/frame[8])
            accent = (1-smooth(edge, edge+.012, abs(wash-.56))) * smooth(.40, .58, breakup)*frame[11]*2.6
            transported = smooth(.015, .45, foam)*frame[11]*(.72+.28*noise(2.4*u, 2.4*v))
            # Partition the authored saturated blend. A painted edge remains ordinary
            # water when the transported field is removed.
            paint = .94*min(1., accent)
            coverage = .94*min(1., accent+transported) - paint
            yield Sample(water, tint*(.97+.03*paper), paint, coverage, sx, sy)
