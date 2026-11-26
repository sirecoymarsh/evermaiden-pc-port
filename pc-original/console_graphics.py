"""Compose NeXAS visual/stand states at their stage coordinates for the PC image bank."""
from functools import lru_cache
import io
from pathlib import Path
import struct

from PIL import Image, ImageOps

from switch_data import dat_rows

STAGE = (1920, 1080)
PC_SIZE = (1280, 720)


def spm_frames(data):
    if data[:13] not in (b"SPM VER-2.02\0", b"SPM VER-2.00\0"):
        raise ValueError("Unknown stand SPM.")
    extra = data[11:12] == b"2"
    count, = struct.unpack_from("<I", data, 13)
    pos = 17
    frames = []
    for _ in range(count):
        n, = struct.unpack_from("<i", data, pos)
        if not 0 <= n <= 4096:
            raise ValueError("Invalid SPM part count.")
        pos += 44 + extra
        parts = []
        for _ in range(n):
            v = struct.unpack_from("<14i", data, pos)
            pos += 56 + extra
            parts.append((v[0], v[1:5], v[7:11]))
        frames.append(parts)
    count, = struct.unpack_from("<I", data, pos)
    pos += 4
    names = []
    for _ in range(count):
        end = data.index(0, pos)
        names.append(data[pos:end].decode("utf-8"))
        pos = end + 1
    return [[(names[n], dst, src) for n,dst,src in frame] for frame in frames]


def tint(im, mode, rgb):
    if not mode:
        return im
    if mode != 8:
        raise ValueError(f"Unsupported visual color mode {mode}")
    lum = ImageOps.grayscale(im)
    channels = [lum.point([v * c // 255 for v in range(256)]) for c in rgb]
    return Image.merge("RGBA", (*channels, im.getchannel("A")))


class PictureBank:
    def __init__(self, assets, aliases, taken, out, *, inventory=False,
                 still_range=range(7000,8500), motion_range=range(8500,9000)):
        self.assets = assets
        self.visuals = dat_rows(assets.read("Config/visual.datu8"))
        self.stands = dat_rows(assets.read("Config/stand.datu8"))
        self.positions = dat_rows(assets.read("Config/standpos.datu8"))
        self.aliases = {int(i):v for i,v in aliases.items()}
        self.free = (i for i in still_range if i not in taken)
        self.motion_free = (i for i in motion_range if i not in taken)
        self.out = out
        self.inventory = inventory
        self.numbers = {}
        self.native = set()

    @lru_cache(maxsize=12)
    def bitmap(self, folder, name):
        if Path(name).name != name:
            raise ValueError("Invalid bitmap name.")
        raw = self.assets.read(folder + "/" + name)
        if self.inventory:
            return None
        with Image.open(io.BytesIO(raw)) as im:
            return im.convert("RGBA")

    @lru_cache(maxsize=20)
    def stand_frames(self, name):
        return spm_frames(self.assets.read("Stand/" + name))

    @lru_cache(maxsize=8)
    def visual(self, index):
        base, diff, x,y,w,h = self.visuals[index][8:14]
        im = self.bitmap("Visual",base)
        layer = self.bitmap("Visual",diff) if diff else None
        if self.inventory:
            return None
        if im.size != (w,h):
            raise ValueError(f"Unexpected dimensions for {base}.")
        if layer:
            im = im.copy()
            im.alpha_composite(layer,(x,y))
        return im

    def stand(self, canvas, info):
        row_idx, pos, dx,dy, mode, rgb = info
        row = self.stands[row_idx]
        anchor = self.positions[pos]
        for name, dest, src in self.stand_frames(row[5])[row[6]]:
            atlas = self.bitmap("Stand",name)
            if self.inventory:
                continue
            w,h = dest[2]-dest[0], dest[3]-dest[1]
            patch = atlas.crop(src)
            if patch.size != (w,h):
                patch = patch.resize((w,h),Image.Resampling.LANCZOS)
            canvas.alpha_composite(tint(patch,mode,rgb),(anchor[0]+dx+dest[0],anchor[1]+dy+dest[1]))

    def number(self, background, stands=(), layers=(), *, motion=False):
        key = background, tuple(stands), tuple(layers), motion
        idx, mode, rgb = background
        if not mode and not stands and not layers and idx in self.aliases:
            self.native.add(self.aliases[idx])
            return self.aliases[idx]
        if key in self.numbers:
            return self.numbers[key]
        number = next(self.motion_free if motion else self.free)
        self.numbers[key] = number
        base = self.visual(idx)
        if self.inventory:
            canvas = None
        else:
            canvas = tint(base,mode,rgb).copy()
        for _,info in stands:
            self.stand(canvas,info)
        for _,kind,ref,x,y,scale_x,scale_y,opacity,pivot_x,pivot_y in layers:
            if opacity == 0:
                continue
            if kind == "visual":
                image = self.visual(ref)
            elif kind == "cutin":
                image = self.bitmap("System",ref)
            else:
                image = None if self.inventory else Image.new("RGBA",STAGE,(0,0,0,255))
            if self.inventory:
                continue
            # Inverse mapping limits work to the visible screen even at 1000% zoom.
            sx, sy = scale_x/100, scale_y/100
            if (sx,sy,x,y) != (1,1,0,0):
                transform = (1/sx,0,pivot_x-(x+pivot_x)/sx,0,1/sy,pivot_y-(y+pivot_y)/sy)
                image = image.transform(STAGE,Image.Transform.AFFINE,transform,Image.Resampling.BILINEAR)
            if opacity != 100:
                image = image.copy()
                image.putalpha(image.getchannel("A").point(lambda a:a*opacity//100))
            canvas.alpha_composite(image)
        if not self.inventory:
            dest = self.out / "grpe" / f"{number:04d}.bmp"
            dest.parent.mkdir(parents=True,exist_ok=True)
            canvas.convert("RGB").resize(PC_SIZE,Image.Resampling.LANCZOS).save(dest)
        return number


class Stage:
    def __init__(self):
        self.background = (4,0,(100,100,100))
        self.stands = {}
        self.layers = {}

    def apply(self, f, a):
        if f == 147:
            self.background = (a[0],a[1],tuple(a[2:5]))
        elif f == 280:
            previous = self.stands.get(a[0])
            x,y = previous[2:4] if previous else (0,0)
            self.stands[a[0]] = [a[1],a[2],x,y,a[5],tuple(a[6:9])]
        elif f == 287 and a[0] in self.stands:
            self.stands[a[0]][2:4] = a[2:4]
        elif f in (282,286):
            if a[0] == -1:
                self.stands.clear()
            else:
                self.stands.pop(a[0],None)
        elif f in (365,374,373):
            if f == 373:
                kind,ref,x,y = "rect",0,a[1],a[2]
            else:
                kind,ref,x,y = "cutin" if f==365 else "visual",a[1],a[2],a[3]
            self.layers[a[0]] = [kind,ref,x,y,100,100,100,0,0]
        elif f == 378:
            if a[0] == -1:
                self.layers.clear()
            else:
                self.layers.pop(a[0],None)
        elif a and a[0] in self.layers:
            layer = self.layers[a[0]]
            if f == 384:
                layer[4:6] = a[2:4]
            elif f == 401 and a[2] == 3:
                layer[6] = a[3]
            elif f == 443:
                layer[2:4] = a[1:3]
            elif f == 444:
                layer[7:9] = a[1:3]
            elif f == 445:
                layer[2] += a[1]
                layer[3] += a[2]

    def picture(self, bank, *, motion=False):
        return bank.number(self.background,tuple((k,tuple(v)) for k,v in sorted(self.stands.items())),
                           tuple((k,*v) for k,v in sorted(self.layers.items()) if v[6] > 0),motion=motion)
