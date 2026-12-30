#!/usr/bin/env python3
"""Blu-ray 3D presets and limits shared by both views. Python stdlib only."""
import json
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

def planes(path):
    """Lengths of the offset metadata messages, and the depth bytes of all 32 planes."""
    lengths, depths = [], [b'']*32
    for n in nals(path):
        k = n.find(b'OFMD')
        if n[0] & 31 == 6 and k >= 0:
            pictures = n[k+11] & 127
            assert n[k+10] & 127 == 32 and len(n) == k + 14 + 32*pictures + 1
            lengths.append(pictures)
            for p in range(32):
                depths[p] += n[k+14 + p*pictures:][:pictures]
    return lengths, depths

def depth_byte(depth):
    return 128 - depth if depth < 0 else depth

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

    # Depths of the 3D planes, with a preset and without one.
    empty = b'\x80'*frames
    want = [empty]*32
    want[0] = bytes([5])*frames
    want[1] = want[2] = bytes([depth_byte(-10)])*frames
    want[31] = bytes([127])*frames
    fixed = ['--mvc-plane', '0:5', '--mvc-plane', '1-2:-10', '--mvc-plane', '31:127']
    for mode, sizes in ((['--mvc-bluray3d'], [24, 24, 12]), (['--mvc'], [60]), (['--mvc', '--keyint', '25'], [25, 25, 10])):
        invoke(*mode, *common, *fixed, '-o', out, src)
        assert planes(out) == (sizes, want), f'fixed depths: {mode}'
        invoke(*mode, *common, '--mvc-plane', '6:-3:3:1', '-o', out, src)
        sizes_now, got = planes(out)
        assert sizes_now == sizes and got[:6] + got[7:] == [empty]*31, f'sweep: {mode}'
        assert {depth_byte(x) for x in (-3, -2, -1, 1, 2, 3)} == set(got[6]), f'sweep: {mode}'
    invoke('--mvc', *common, '-o', out, src)
    assert planes(out) == ([60], [empty]*32) and 14 not in [n[0] & 31 for n in nals(out)], 'default structure'
    piped = subprocess.run([EXE, '--mvc', *common, '-o', '-', str(src)], capture_output=True, timeout=120)
    assert piped.returncode == 0 and piped.stdout == out.read_bytes(), 'output to a pipe'

    # Input with the right eye first gives the same stream as the usual order.
    y4m, half = src.read_bytes(), 512*384
    start = y4m.index(b'\n') + 1
    size = len(b'FRAME\n') + 512*768*3//2
    swapped = d/'bt.y4m'
    with open(swapped, 'wb') as f:
        f.write(y4m[:start])
        for i in range(start, len(y4m), size):
            p = y4m[i+6:i+size]
            u, v = p[2*half:2*half+half//2], p[2*half+half//2:]
            f.write(b'FRAME\n' + p[half:2*half] + p[:half] + b''.join(c[half//4:] + c[:half//4] for c in (u, v)))
    invoke('--mvc', *common, '--mvc-swap-eyes', '-o', d/'swapped.mvc', swapped)
    assert (d/'swapped.mvc').read_bytes() == out.read_bytes(), 'swapped eyes'
    invoke('--mvc', *common, '-o', d/'swapped.mvc', swapped)
    assert (d/'swapped.mvc').read_bytes() != out.read_bytes(), 'the test cannot tell the eyes apart'

    # A GOP longer than the 127 pictures of one message gets several.
    long_src = d/'long.y4m'
    make_source(long_src, 128, 128, 150)
    invoke('--mvc', *common, '--keyint', '1000', '--scenecut', '0', '--mvc-plane', '3:7', '-o', out, long_src)
    sizes_now, got = planes(out)
    assert sizes_now == [127, 23] and got[3] == bytes([7])*150, sizes_now

    # A batch job, and input that must be refused.
    job = d/'job.json'
    job.write_text(json.dumps([{'type': 'static', 'plane': 4, 'depth': -8}]))
    invoke('--mvc-bluray3d', *common, '--mvc-plane-job', job, '-o', out, src)
    assert planes(out)[1][4] == bytes([depth_byte(-8)])*frames, 'batch job'
    for bad in ('0:0', '32:5', '0:128', '0:-128', '0', 'x:5', '0:5:-5:1', '0:1:5:0'):
        invoke('--mvc-bluray3d', *common, '--mvc-plane', bad, '-o', out, src, ok=False)
    invoke('--mvc-bluray3d', *common, '--mvc-plane', '1:5', '--mvc-plane', '0-2:6', '-o', out, src, ok=False)
    invoke('--mvc-bluray3d', *common, '--mvc-plane-job', d/'missing.json', '-o', out, src, ok=False)

    # A preset is only a collection of options: the same ones by hand give the same stream.
    hand = ['--mvc', '--bluray-compat', '--aud', '--pic-struct',
            '--level', '4.1', '--slices', '6', '--bframes', '3', '--ref', '3', '--weightp', '1', '--sar', '1:1',
            '--keyint', '24', '--vbv-maxrate', '40000', '--vbv-bufsize', '20000',
            '--mvc-dependent-vbv-maxrate', '40000', '--mvc-dependent-vbv-bufsize', '20000', '--mvc-combined-vbv-bufsize', '20000']
    for preset, extra in (('--mvc-bluray3d', ['--mvc-combined-vbv-maxrate', '40000']),
                          ('--mvc-bluray3d-max', ['--mvc-combined-vbv-maxrate', '60000', '--no-deblock'])):
        a, b = d/'preset.mvc', d/'hand.mvc'
        invoke(preset, *common, '--crf', '30', '-o', a, src)
        invoke(*hand, *extra, *common, '--crf', '30', '-o', b, src)
        assert a.read_bytes() == b.read_bytes(), f'{preset} is more than its options'
    # Speed and quality are part of a preset too, and the user's own win in any order.
    layout, a, b = ['--mvc-layout', 'tb'], d/'preset.mvc', d/'hand.mvc'
    invoke('--mvc-bluray3d', *layout, '-o', a, src)
    invoke(*hand, '--mvc-combined-vbv-maxrate', '40000', *layout, '--preset', 'slower', '--crf', '14', '-o', b, src)
    # This source reaches rate control that depends on thread timing here, so compare the recorded settings.
    settings = [re.search(rb'options: [^\0]*', x.read_bytes()).group(0) for x in (a, b)]
    assert settings[0] == settings[1] and b'crf=14.0' in settings[0], 'speed and quality of the preset'
    invoke('--mvc-bluray3d', *common, '--crf', '30', '-o', a, src)
    invoke(*common, '--crf', '30', '--mvc-bluray3d', '-o', b, src)
    assert a.read_bytes() == b.read_bytes(), 'order of the options'
    invoke('--mvc-bluray3d', '--mvc-no-bluray-compat', '--mvc-no-empty-planes', *common, '-o', out, src)
    assert planes(out)[0] == [] and 14 in [n[0] & 31 for n in nals(out)], 'parts of a preset turned off'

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
