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
from collections import Counter, defaultdict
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


def view_info(r):
    """Screen the same full 2D UNORM/sRGB views as nx_tsnc_view."""
    fmt = int(r['view_format'])
    if (fmt not in (131,132,133,134,139,141) or fmt != int(r['storage_format'])
            or r.get('view_swizzle_valid') != '1' or r.get('aspect') != '1'):
        return None
    fields = r['view_swizzle'].split(',')
    if len(fields)!=4 or any(v not in '0123456' or len(v)!=1 for v in fields):
        return None
    swizzle = ''.join('RGBA'[i] if v=='0' else '_01RGBA'[int(v)] for i,v in enumerate(fields))
    return (int(r['slot']), int(r['element']), fmt, swizzle)


def screen(captures, minimum=2):
    groups = defaultdict(set)
    arrays = defaultdict(set)
    frames, blocked, layouts = set(), set(), defaultdict(set)
    screened, rejected = set(), Counter()
    valid_modes = {'shared-implicit','shared-lod','shared-grad'}
    for rows in captures:
        checked = defaultdict(list)
        draws = defaultdict(set)
        for r in rows:
            frame = (r['present'],r['submission'])
            live = r['role']=='tsnc-binding'
            if live or r['role']=='tsnc-screen':
                screened.add(frame)
                frames.add(frame)
            if r['image'] == '0':
                continue
            if r['role'] in {'storage-binding','color','depth','compute-image','texture-clear-output'}:
                blocked.add(r['image'])
            if not live and r['role'] != 'sampled-binding':
                continue
            if live and r['status'] not in valid_modes:
                blocked.add(r['image'])
            frames.add(frame)
            fmt = int(r['storage_format'])
            if r['write_sequence'] != '0' or r['bc_parent_image'] != '0':
                blocked.add(r['image'])
            if not 131<=fmt<=146 or r['stage']!='1':
                blocked.add(r['image'])
                continue
            w,h,mips = (int(r[k]) for k in ('width','height','mips'))
            if not (0<w<=16384 and 0<h<=16384 and 1<mips<=max(w,h).bit_length()):
                continue
            draw = (frame,r['pass'],r['draws'],r['dispatches'],r['shader'],w,h,mips)
            if live:
                checked[draw].append((identity(r),view_info(r),r['status']))
            if int(r['layers'])>1 and r['mip']=='0' and r['layer']=='0':
                arrays[(identity(r),fmt,w,h,int(r['layers']))].add(frame)
            if (any(r[k]!='1' for k in ('layers','samples','depth')) or r['mip']!='0'
                    or r['layer']!='0' or r['pool']=='0' or (not live and r['status']!='metadata')
                    or int(r['guest_bytes'])<=0 or int(r['guest_offset'])<0):
                blocked.add(r['image'])
                continue
            key = identity(r)
            layouts[r['image']].add((key,fmt,r['view_format'],r['view_swizzle'],w,h,mips))
            view = view_info(r)
            if not view or view[0]<0 or view[1]<0:
                blocked.add(r['image'])
            if not live:
                draws[draw].add((key,view))
        for draw, entries in checked.items():
            modes = {status for _,_,status in entries}
            mode = entries[0][2] if len(entries)==3 and len(modes)==1 else 'incomplete'
            if mode not in valid_modes:
                rejected[mode] += 1
                blocked.update(k[0] for k,_,_ in entries)
                continue
            draws[draw] = {(k,v) for k,v,_ in entries}
        for draw,images in draws.items():
            frame,_,_,_,shader,w,h,mips = draw
            if frame in screened and draw not in checked:
                continue
            mode = checked[draw][0][2] if draw in checked else 'unverified'
            if mode!='unverified' and mode not in valid_modes:
                continue
            # One image in two slots can carry distinct UVs. Never drop that
            # fourth binding by collapsing a draw to unique image handles.
            if (len(images)==3 and len({k for k,_ in images})==3
                    and len({v[:2] for _,v in images if v})==3):
                groups[(tuple(sorted(images)),shader,w,h,mips,mode)].add(frame)

    candidates = []
    for (items,shader,w,h,mips,mode),seen in groups.items():
        # Never promote a legacy estimate in a partially screened archive.
        if screened and mode=='unverified':
            continue
        if len(seen)<minimum or any(k[0] in blocked or len(layouts[k[0]])!=1 for k,_ in items):
            continue
        ranges = [(k[1],k[2],k[2]+k[3]) for k,_ in items]
        if any(a==b and start<end2 and start2<end for i,(a,start,end) in enumerate(ranges)
               for b,start2,end2 in ranges[:i]):
            continue
        views = sorted(v for _,v in items)
        formats = sorted(v[2] for v in views)
        bindings = [dict(slot=s, element=e, format=f, swizzle=sw,
                         needs_opaque_proof=mode=='unverified' and f in (133,134) and 'A' in sw)
                    for s,e,f,sw in views]
        native = sum(bc_bytes(w,h,mips,8 if f in (131,132,133,134,139,140) else 16)
                     for f in formats)
        cost = high_bytes(w,h,mips)
        candidates.append((native-cost,items,dict(shader=shader,sampling=mode,extent=[w,h],mips=mips,
                           formats=formats,bindings=bindings,observations=len(seen),native_payload=native,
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
    return dict(captured_submissions=len(frames),screened_submissions=len(screened),
                rejected_checks=dict(sorted(rejected.items())),repeated_triplets=len(candidates),
                disjoint_positive_triplets=len(selected),
                estimated_payload_delta=sum(r['delta'] for r in selected),
                requiring_opacity_check=sum(any(b['needs_opaque_proof'] for b in r['bindings'])
                                            for r in selected),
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
