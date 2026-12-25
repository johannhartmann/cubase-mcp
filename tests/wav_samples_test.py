import os
import struct
import tempfile
import unittest
from wav_samples import left_channel


class WavSamplesTest(unittest.TestCase):
    def decode(self, kind, bits, data, extensible=False):
        width = bits // 8
        fmt = struct.pack('<HHIIHH', 0xfffe if extensible else kind, 2, 48000, 48000*width*2, width*2, bits)
        if extensible:
            fmt += struct.pack('<HHI', 22, bits, 3) + struct.pack('<IHH8s', kind, 0, 0x10, b'\x80\0\0\xaa\0\x38\x9b\x71')
        chunks = b'fmt ' + struct.pack('<I', len(fmt)) + fmt + b'data' + struct.pack('<I', len(data)) + data
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'test.wav')
            with open(path, 'wb') as stream:
                stream.write(b'RIFF' + struct.pack('<I', 4+len(chunks)) + b'WAVE' + chunks)
            return left_channel(path)

    def test_pcm_and_float_have_the_same_left_channel(self):
        expected = ([-0.5, 0.25], 48000)
        self.assertEqual(self.decode(1, 16, struct.pack('<hhhh', -16384, 300, 8192, -300)), expected)
        self.assertEqual(self.decode(3, 32, struct.pack('<ffff', -0.5, 0.8, 0.25, -0.8)), expected)
        self.assertEqual(self.decode(3, 64, struct.pack('<dddd', -0.5, 0.8, 0.25, -0.8)), expected)
        self.assertEqual(self.decode(3, 32, struct.pack('<ffff', -0.5, 0.8, 0.25, -0.8), True), expected)

    def test_partial_frame_is_rejected(self):
        with self.assertRaises(ValueError):
            self.decode(3, 32, b'\0'*7)


if __name__ == '__main__': unittest.main()
