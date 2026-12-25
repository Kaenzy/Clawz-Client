"""Bake the classic Bedrock adult cat and its sitting pose into a WPF resource.
Usage: python -P shared/Launcher/Art/import_cat.py geometry.json animations.json texture.png output.xaml
(allblackcat.png -> BlackCat.xaml for 1.1.5, white.png -> WhiteCat.xaml for the GDK versions, both in this folder)
Source: Mojang/bedrock-samples @ a3b394c507a6b11a3c6f61552e778ff5c4b89fd2
Paths under resource_pack: models/entity/cat.geo.json, animations/cat.animation.json,
textures/entity/cat/allblackcat.png. See Mojang-LICENSE.md.
"""
from collections import defaultdict
import json
import math
from pathlib import Path
import sys
from xml.etree import ElementTree as ET

from PIL import Image

def rotate_x(p, pivot, angle):
    x, y, z = (a-b for a, b in zip(p, pivot))
    c, s = math.cos(math.radians(angle)), math.sin(math.radians(angle))
    return (x+pivot[0], y*c-z*s+pivot[1], y*s+z*c+pivot[2])

def wpf(p):
    return (p[0], p[1], -p[2])

def fmt(p):
    return ",".join(format(round(v, 5), "g") for v in p)

def bake(geometry_path, animation_path, texture_path, out):
    model = json.loads(geometry_path.read_text())["geometry.cat"]
    bones = {bone["name"]: bone for bone in model["bones"]}
    sit = json.loads(animation_path.read_text())["animations"]["animation.cat.sit"]["bones"]
    skin = Image.open(texture_path).convert("RGBA")
    assert skin.size == (model["texturewidth"], model["textureheight"])
    def pose(p, name):
        bone = bones[name]
        pivot = wpf(bone["pivot"])
        channel = sit[name.lower()]
        p = rotate_x(p, pivot, channel.get("rotation", [0])[0])
        p = tuple(a+b for a, b in zip(p, wpf(channel["position"])))
        return pose(p, bone["parent"]) if "parent" in bone else p

    neck = pose(wpf(bones["head"]["pivot"]), "head")
    groups = {"Body": defaultdict(list), "Head": defaultdict(list)}
    for name, bone in bones.items():
        is_head = name == "head"
        pivot = wpf(bone["pivot"])
        def point(p):
            if is_head:
                # Aim the head independently about the seated neck.
                return tuple(a-b+c for a,b,c in zip(p, pivot, neck))
            return pose(rotate_x(p, pivot, bone.get("bind_pose_rotation", [0])[0]), name)
        group = groups["Head" if is_head else "Body"]
        for cube in bone["cubes"]:
            x,y,z = cube["origin"]
            w,h,d = map(int, cube["size"])
            u,v = map(int, cube["uv"])
            corners = [point(wpf((x+i*w,y+j*h,z+k*d))) for i,j,k in
                       [(0,1,0),(1,1,0),(1,0,0),(0,0,0),(0,1,1),(1,1,1),(1,0,1),(0,0,1)]]
            for ids, left, top, width, height in [
                ((0,1,2,3),u+d,v+d,w,h), ((5,4,7,6),u+2*d+w,v+d,w,h),
                ((4,0,3,7),u+d+w,v+d,d,h), ((1,5,6,2),u,v+d,d,h),
                ((4,5,1,0),u+d,v,w,d), ((3,2,6,7),u+d+w,v,w,d)]:
                a,b,_,e = [corners[i] for i in ids]
                def at(s,t):
                    return tuple(a[i]+(b[i]-a[i])*s/width+(e[i]-a[i])*t/height for i in range(3))
                # One material per palette color; merge horizontal runs of texels.
                for row in range(height):
                    col = 0
                    while col < width:
                        color = skin.getpixel((left+col,top+row))
                        end = col+1
                        while end < width and skin.getpixel((left+end,top+row)) == color:
                            end += 1
                        if color[3]:
                            group[color].extend([at(col,row),at(col,row+1),at(end,row+1),at(end,row)])
                        col = end
    root = ET.Element("ResourceDictionary", {"xmlns":"http://schemas.microsoft.com/winfx/2006/xaml/presentation",
                                             "xmlns:x":"http://schemas.microsoft.com/winfx/2006/xaml"})
    root.append(ET.Comment(" Generated from Mojang Bedrock samples by shared/Launcher/Art/import_cat.py. "))
    ET.SubElement(root,"Point3D",{"x:Key":"Neck"}).text = fmt(neck)
    for name, colors in groups.items():
        group = ET.SubElement(root, "Model3DGroup", {"x:Key":name})
        for (r,g,b,alpha), points in sorted(colors.items()):
            model = ET.SubElement(group,"GeometryModel3D")
            mat = ET.SubElement(model,"GeometryModel3D.Material")
            ET.SubElement(mat,"DiffuseMaterial", {"Brush":f"#{alpha:02X}{r:02X}{g:02X}{b:02X}"})
            geo = ET.SubElement(model,"GeometryModel3D.Geometry")
            indices = (str(n+i) for n in range(0,len(points),4) for i in (0,1,2,0,2,3))
            ET.SubElement(geo,"MeshGeometry3D",{"Positions":" ".join(map(fmt,points)),
                                                "TriangleIndices":" ".join(indices)})
    ET.indent(root)
    out.write_bytes(ET.tostring(root,encoding="utf-8")+b"\n")

if __name__ == "__main__":
    bake(*map(Path, sys.argv[1:]))
