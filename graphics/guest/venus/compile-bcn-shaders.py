# SPDX-License-Identifier: MIT
"""Compile the pinned bcn_layer compute-to-buffer decoders for Venus."""

import struct
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


SIGNED_RGTC = '''
float venus_decode_rgtc(uvec2 payload, int pixel, bool signed_format)
{
    if (!signed_format)
        return decode_alpha_rgtc(payload, pixel);
    int a = max(bitfieldExtract(int(payload.x), 0, 8), -127);
    int b = max(bitfieldExtract(int(payload.x), 8, 8), -127);
    int bit_offset = 16 + pixel * 3;
    uint code;
    if (bit_offset <= 29)
        code = bitfieldExtract(payload.x, bit_offset, 3);
    else if (bit_offset >= 32)
        code = bitfieldExtract(payload.y, bit_offset - 32, 3);
    else
        code = (payload.x >> 31) | ((payload.y & 3u) << 1);
    if (code == 0u)
        return float(a) / 127.0;
    if (code == 1u)
        return float(b) / 127.0;
    if (a > b)
        return mix(float(a), float(b), float(code - 1u) / 7.0) / 127.0;
    if (code >= 6u)
        return code == 6u ? -1.0 : 1.0;
    return mix(float(a), float(b), float(code - 1u) / 5.0) / 127.0;
}
'''


def adapt(shader, text):
    # The descriptor begins at an aligned offset, with an intra-alignment
    # displacement in the same push-constant slot as the unused source offset.
    text = text.replace('uInput.data[', 'uInput.data[offset + ')
    if shader == 'rgtc':
        text = text.replace('void main()', SIGNED_RGTC + '\nvoid main()', 1)
        text = text.replace('    rg.x = decode_alpha_rgtc(payload.xy, linear_pixel);',
                            '    bool snorm = format == VK_FORMAT_BC4_SNORM_BLOCK ||\n'
                            '                 format == VK_FORMAT_BC5_SNORM_BLOCK;\n'
                            '    rg.x = venus_decode_rgtc(payload.xy, linear_pixel, snorm);')
        text = text.replace('decode_alpha_rgtc(payload.zw, linear_pixel)',
                            'venus_decode_rgtc(payload.zw, linear_pixel, snorm)')
        text = text.replace('packUnorm4x8(rg)', 'snorm ? packSnorm4x8(rg) : packUnorm4x8(rg)')
    return text


def main():
    compiler, source, output = sys.argv[1:]
    source = Path(source).resolve()
    with TemporaryDirectory() as directory, Path(output).open('w') as header:
        for shader in ('s3tc', 'rgtc', 'bc6', 'bc7'):
            code = Path(directory) / (shader + '.comp')
            code.write_text(adapt(shader, (source / code.name).read_text()))
            binary = code.with_suffix('.spv')
            subprocess.run([compiler, '--target-env=vulkan1.1', '-O', '-c', '-I', str(source),
                            str(code), '-o', str(binary)], check=True)
            words = [word for (word,) in struct.iter_unpack('<I', binary.read_bytes())]
            header.write(f'static const uint32_t vn_bcn_{shader}_spv[] = {{\n')
            for i in range(0, len(words), 8):
                header.write('   ' + ', '.join(f'0x{word:08x}' for word in words[i:i + 8]) + ',\n')
            header.write('};\n')


if __name__ == '__main__':
    main()
