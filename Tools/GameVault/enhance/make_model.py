# Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Makes VideoCommon/GvEnhance/Model.cpp: the AI Enhance model (Real-ESRGAN realesr-general-x4v3, BSD-3-Clause, from
# https://github.com/xinntao/Real-ESRGAN/releases) as 16-bit floats, plus its right answer to the self-test picture.
#   python make_model.py <realesr-general-x4v3.pth>
import os
import sys

import numpy as np
import torch
import torch.nn.functional as F

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', '..', '..', 'Source', 'Core', 'VideoCommon', 'GvEnhance')
sd = torch.load(sys.argv[1], weights_only=True, map_location='cpu')
sd = sd.get('params', sd)
convs = [k[:-7] for k in sd if sd[k].dim() == 4]


def after(c):
    k = 'body.%d.weight' % (int(c.split('.')[1]) + 1)
    return k if k in sd and sd[k].dim() == 1 else None


def pad4(x, axis):
    p = [(0, 0)] * x.ndim
    p[axis] = (0, -x.shape[axis] % 4)
    return np.pad(x, p)


groups, data = [], []
for c in convs:
    w, b = sd[c + '.weight'].float().numpy(), sd[c + '.bias'].float().numpy()
    slope = sd[after(c)].float().numpy() if after(c) else np.ones(len(b), np.float32)
    w = pad4(pad4(w, 0), 1)
    o, i = w.shape[0] // 4, w.shape[1] // 4
    data += [w.reshape(o, 4, i, 4, 9).transpose(0, 4, 2, 3, 1).ravel(), pad4(b, 0), pad4(slope, 0)]
    groups.append((i, o))
flat = np.concatenate(data).astype('<f2')
assert len(flat) % 4 == 0 and np.isfinite(flat).all()


def picture(n=144):   # Engine.cpp's TestPicture()
    v, seed = np.zeros((n, n, 3), np.uint8), 12345
    for y in range(n):
        for x in range(n):
            seed = (seed * 1103515245 + 12345) & 0xffffffff
            noise, check, ring = (seed >> 16) % 24, ((x // 9 + y // 9) & 1) * 60, ((x * x + y * y) // 300 & 1) * 50
            v[y, x] = [min(255, x + check + noise), min(255, y + ring + noise), min(255, (x + y) // 2 + check // 2 + ring)]
    return v


with torch.no_grad():   # with the full 32-bit numbers: the 16-bit ones must match it too
    x = torch.from_numpy(picture()).permute(2, 0, 1)[None].float() / 255
    y = x
    for c in convs:
        y = F.conv2d(y, sd[c + '.weight'].float(), sd[c + '.bias'].float(), padding=1)
        if after(c):
            y = F.prelu(y, sd[after(c)].float())
    y = F.pixel_shuffle(y, 4) + F.interpolate(x, scale_factor=4, mode='nearest')
    answer = (y[0].clamp(0, 1) * 255).round().byte().permute(1, 2, 0).numpy()[::24, ::24].ravel()

words = flat.tobytes()
words = np.frombuffer(words, '<u8')
with open(os.path.join(OUT, 'Model.cpp'), 'w', newline='\n') as f:
    f.write('// Made by Tools/GameVault/enhance/make_model.py - do not edit by hand.\n'
            '// Real-ESRGAN realesr-general-x4v3, Copyright (c) 2021, Xintao Wang, BSD-3-Clause (LICENSE.txt here),\n'
            '// trained further for old game textures by Game Vault, with CC0 art and OFL fonts only.\n'
            '// SPDX-License-Identifier: BSD-3-Clause\n\n#include "VideoCommon/GvEnhance/Engine.h"\n\n'
            '// clang-format off\nnamespace GvEnhance\n{\n')
    f.write('const size_t k_model_floats = %d;\nconst size_t k_model_conv_count = %d;\n' % (len(flat), len(groups)))
    f.write('const u32 k_model_convs[][2] = {%s};\n' % ', '.join('{%d, %d}' % g for g in groups))
    f.write('const u8 k_test_answer[] = {\n')
    for i in range(0, len(answer), 24):
        f.write(','.join(map(str, answer[i:i + 24])) + ',\n')
    f.write('};\nconst u64 k_model[] = {\n')
    for i in range(0, len(words), 6):
        f.write(','.join('0x%xu' % w for w in words[i:i + 6]) + ',\n')
    f.write('};\n}  // namespace GvEnhance\n')
print(len(flat), 'numbers,', len(answer), 'test answers,', os.path.getsize(os.path.join(OUT, 'Model.cpp')) // 1024, 'KB')
