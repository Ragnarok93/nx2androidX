"""Screen captured fragment bindings for repeated TSNC material candidates.

Captures can omit unchanged bindings. Co-occurrence suggests what to investigate,
never which textures can be substituted. No texture bytes or device access needed.
"""
import argparse
import csv
import io
import json
import re
import zipfile
from collections import defaultdict
from pathlib import Path


def bc_bytes(w, h, mips, block):
    return sum(((max(1, w >> k)+3)//4)*((max(1, h >> k)+3)//4)*block
               for k in range(mips))


def high_bytes(w, h, mips):
    """Two full and two half-sized BC1 pyramids plus the GPU's FP32 model."""
    return (7472 + 2*bc_bytes(w,h,mips,8) +
            2*bc_bytes(max(1,w//2),max(1,h//2),max(1,mips-1),8))


def identity(r):
    return (r['image'], r['pool'], int(r['guest_offset']), int(r['guest_bytes']))


def screen(captures, minimum=2):
    groups = defaultdict(set)
    arrays = defaultdict(set)
    frames, blocked, layouts = set(), set(), defaultdict(set)
    for rows in captures:
        draws = defaultdict(dict)
        for r in rows:
            if r['image'] == '0':
                continue
            if r['role'] in {'storage-binding','color','depth','compute-image','texture-clear-output'}:
                blocked.add(r['image'])
            if r['role'] != 'sampled-binding':
                continue
            frame = (r['present'],r['submission'])
            frames.add(frame)
            fmt = int(r['storage_format'])
            if r['write_sequence'] != '0' or r['bc_parent_image'] != '0':
                blocked.add(r['image'])
            if r['stage']!='1' or not 131<=fmt<=146:
                continue
            w,h,mips = (int(r[k]) for k in ('width','height','mips'))
            if not (0<w<=16384 and 0<h<=16384 and 1<mips<=max(w,h).bit_length()):
                continue
            if int(r['layers'])>1 and r['mip']=='0' and r['layer']=='0':
                arrays[(identity(r),fmt,w,h,int(r['layers']))].add(frame)
            if any(r[k]!='1' for k in ('layers','samples','depth')) or r['mip']!='0' or r['layer']!='0':
                continue
            if r['pool']=='0' or r['status']!='metadata' or int(r['guest_bytes'])<=0:
                continue
            key = identity(r)
            layouts[r['image']].add((key,fmt,r['view_format'],r['view_swizzle'],w,h,mips))
            draw = (frame,r['pass'],r['draws'],r['dispatches'],r['shader'],w,h,mips)
            draws[draw][key] = fmt
        for (frame,_,_,_,shader,w,h,mips),images in draws.items():
            if len(images)==3:
                groups[(tuple(sorted(images.items())),shader,w,h,mips)].add(frame)

    candidates = []
    for (items,shader,w,h,mips),seen in groups.items():
        if len(seen)<minimum or any(k[0] in blocked or len(layouts[k[0]])!=1 for k,_ in items):
            continue
        ranges = [(k[1],k[2],k[2]+k[3]) for k,_ in items]
        if any(a==b and start<end2 and start2<end for i,(a,start,end) in enumerate(ranges)
               for b,start2,end2 in ranges[:i]):
            continue
        formats = sorted(f for _,f in items)
        native = sum(bc_bytes(w,h,mips,8 if f in (131,132,133,134,139,140) else 16)
                     for f in formats)
        cost = high_bytes(w,h,mips)
        candidates.append((native-cost,items,dict(shader=shader,extent=[w,h],mips=mips,
                           formats=formats,observations=len(seen),native_payload=native,
                           high_payload=cost,delta=native-cost)))
    # Greedy, disjoint guest ranges only. Results are raw payload estimates.
    used, selected = [], []
    for delta,items,info in sorted(candidates,key=lambda c:-c[0]):
        if delta<=0:
            continue
        spans = [(k[1],k[2],k[2]+k[3]) for k,_ in items]
        if any(a==b and start<end2 and start2<end for a,start,end in spans for b,start2,end2 in used):
            continue
        used.extend(spans)
        selected.append(info)
    ranked_arrays = sorted((dict(guest_bytes=key[3],layers=layers,extent=[w,h],
                                 format=fmt,observations=len(seen))
                            for (key,fmt,w,h,layers),seen in arrays.items() if len(seen)>=minimum),
                           key=lambda r:-r['guest_bytes'])
    return dict(captured_submissions=len(frames), repeated_triplets=len(candidates),
                disjoint_positive_triplets=len(selected),
                estimated_payload_delta=sum(r['delta'] for r in selected),
                largest_excluded_arrays=ranked_arrays[:5], candidates=selected)


def read_capture(archive):
    for item in archive.infolist():
        if re.fullmatch(r'history/slot-\d+/metadata/surface_usage\.tsv',item.filename):
            if item.file_size>64*1024*1024:
                raise ValueError('Oversize capture metadata')
            with archive.open(item) as f, io.TextIOWrapper(f,encoding='utf-8') as stream:
                yield csv.DictReader(stream,delimiter='\t')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive',type=Path)
    args = parser.parse_args()
    with zipfile.ZipFile(args.archive) as z:
        print(json.dumps(screen(read_capture(z)),indent=2))
