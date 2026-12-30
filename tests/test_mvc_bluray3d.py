#!/usr/bin/env python3
"""Blu-ray 3D presets and limits shared by both views. Python stdlib only."""
import pathlib
import random
import re
import subprocess
import sys
import tempfile

EXE = str(pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else './x264').resolve())

def invoke(*args, ok=True):
    p = subprocess.run([EXE, *map(str, args)], capture_output=True, timeout=120)
    assert (p.returncode == 0) == ok, f'{args}: exit {p.returncode}\n{p.stderr.decode(errors="replace")[-1500:]}'
    return p.stderr

def nals(path):
    return [x for x in re.split(b'\x00\x00\x00\x01|\x00\x00\x01', path.read_bytes()) if x]

def make_source(path, w, h, count):
    """Moving texture with a burst of noise, so that a limit is really reached."""
    rnd = random.Random(1)
    ramp = bytes(x*3 % 256 for x in range(256)) * (w//256 + 2)
    with open(path, 'wb') as f:
        f.write(f'YUV4MPEG2 W{w} H{h} F24000:1001 Ip A1:1 C420jpeg\n'.encode())
        for n in range(count):
            f.write(b'FRAME\n')
            if count//3 <= n < count//2:
                f.write(rnd.randbytes(w*h))
            else:
                f.write(b''.join(ramp[(y*2 + n*9) % 256:][:w] for y in range(h)))
            f.write(bytes([128]) * (w*h//2))

def fill(trace):
    return [float(line.split(',')[4]) for line in trace.read_text().splitlines()[1:]]

with tempfile.TemporaryDirectory(prefix='x264-mvc-bd3d-') as work:
    d = pathlib.Path(work)
    src, trace = d/'tb.y4m', d/'trace.csv'
    frames = 60
    make_source(src, 512, 768, frames) # x264 needs 24 macroblock rows for six slice threads
    common = ['--mvc-layout', 'tb', '--preset', 'veryfast']

    # Structure of the stream: Annex A of the BDA white paper 2.B, July 2011.
    out = d/'bd.mvc'
    log = invoke('--mvc-bluray3d', *common, '-o', out, src)
    units = nals(out)
    types = [n[0] & 31 for n in units]
    assert 14 not in types, 'prefix NAL unit in the base view'
    assert types.count(1) + types.count(5) == 6*frames, 'base view needs six slices per picture'
    assert types.count(20) == 6*frames, 'dependent view needs six slices per picture'
    assert types.count(5) == 6*3 and types.count(15) == 3, 'one keyframe per second, each with its headers'
    assert all(n[3] == 41 for n in units if n[0] & 31 in (7, 15)), 'level 4.1'
    assert b'peak 40000 kb/s, buffer 20000 kbit for both views together' in log

    # Offset metadata: 32 empty sequences that cover every picture, also of the short last GOP.
    lengths = []
    for n in units:
        k = n.find(b'OFMD')
        if n[0] & 31 != 6 or k < 0:
            continue
        count, pictures = n[k+10] & 127, n[k+11] & 127
        assert count == 32 and n[k+14:] == b'\x80'*(32*pictures + 1), 'offset metadata'
        nest = n.index(0x40, 2)
        assert sum(n[2:nest]) == len(n) - nest - 1, 'size of the nesting message'
        lengths.append(pictures)
    assert lengths == [24, 24, 12], lengths

    # Explicit options win, in any order.
    for args in (['--slices', '4', '--mvc-bluray3d'], ['--mvc-bluray3d', '--slices', '4']):
        invoke(*args, *common, '-o', out, src)
        assert [n[0] & 31 for n in nals(out)].count(20) == 4*frames, 'preset overrode an explicit option'
    log = invoke('--mvc-bluray3d-max', *common, '-o', out, src)
    assert b'peak 60000 kb/s' in log
    log = invoke('--mvc-bluray3d-max', '--mvc-combined-vbv-maxrate', '48000', *common, '-o', out, src)
    assert b'peak 48000 kb/s' in log

    # Without a limit, coding both views at the same time changes nothing.
    for extra in ([], ['--mvc-inter-b'], ['--mvc-no-inter']):
        a, b = d/'overlap.mvc', d/'serial.mvc'
        params = ['--mvc', *extra, *common, '--crf', '24', '--slices', '4', '--threads', '4', '--sliced-threads']
        invoke(*params, '-o', a, src)
        invoke(*params, '--mvc-serial', '-o', b, src)
        assert a.read_bytes() == b.read_bytes(), f'overlap changed the output: {extra}'

    # The buffer both views share must never run empty.
    limit = ['--mvc-combined-vbv-maxrate', '4000', '--mvc-combined-vbv-bufsize', '4000', '--mvc-rc-trace', trace]
    for mode in (['--crf', '16'], ['--mvc-combined-bitrate', '3000']):
        for split in ('auto', 'even', '60'):
            log = invoke('--mvc', *common, *mode, *limit, '--mvc-split', split, '-o', out, src)
            levels = fill(trace)
            assert len(levels) == frames and min(levels) >= 0, (mode, split, min(levels))
            assert b'violations' not in log and b'underflow' not in log, (mode, split)
        assert min(levels) < 3000, 'the source never reached the limit'

    for bad in ('0', '100', 'x'):
        invoke('--mvc', *common, '--mvc-split', bad, '-o', out, src, ok=False)
    invoke('--mvc', *common, '--mvc-combined-vbv-maxrate', '1500', '-o', out, src, ok=False)
print('x264 MVC Blu-ray 3D and shared limit tests passed')
