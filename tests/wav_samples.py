"""Read the left channel of PCM/IEEE-float WAV fixtures with the standard library."""
import struct


def left_channel(path):
    with open(path, 'rb') as stream:
        header = stream.read(12)
        if header[:4] != b'RIFF' or header[8:] != b'WAVE':
            raise ValueError('Expected RIFF/WAVE')
        fmt = data = None
        while chunk := stream.read(8):
            if len(chunk) != 8:
                raise ValueError('Truncated WAV chunk')
            name, size = struct.unpack('<4sI', chunk)
            payload = stream.read(size)
            if len(payload) != size:
                raise ValueError('Truncated WAV payload')
            if size & 1:
                stream.read(1)
            if name == b'fmt ': fmt = payload
            if name == b'data': data = payload
    if fmt is None or len(fmt) < 16 or data is None:
        raise ValueError('Missing WAV format/data')
    kind, channels, rate, _, stride, bits = struct.unpack_from('<HHIIHH', fmt)
    if kind == 0xfffe and len(fmt) >= 40:
        kind = struct.unpack_from('<H', fmt, 24)[0]
    width = bits // 8
    if not channels or not rate or width not in (1, 2, 3, 4, 8) or bits % 8 or stride != channels * width or len(data) % stride:
        raise ValueError('Invalid WAV frame layout')
    if kind == 3 and bits in (32, 64):
        code = '<f' if bits == 32 else '<d'
        samples = [struct.unpack_from(code, data, at)[0] for at in range(0, len(data), stride)]
    elif kind == 1 and bits in (8, 16, 24, 32):
        scale = float(1 << (bits - 1))
        samples = [(int.from_bytes(data[at:at+width], 'little', signed=bits != 8) - (128 if bits == 8 else 0)) / scale
                   for at in range(0, len(data), stride)]
    else:
        raise ValueError(f'Unsupported WAV encoding {kind}/{bits}')
    return samples, rate
