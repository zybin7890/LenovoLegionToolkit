"""Exercise firmware transactions only against temporary regular files."""
from pathlib import Path
import sys
import tempfile
import struct
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'src/gui'))
import boot_logo as logo


class Firmware(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.dest = self.root/'Logo'
        self.image = struct.pack('<2sI4xIIiiHHI24x', b'BM', 58, 54, 40, 1, 1, 1, 24, 0)
        (self.root/logo.INFO).write_bytes(struct.pack('<IBiiB', 7, 0, 1, 1, 16))
        (self.root/logo.CHECK).write_bytes(struct.pack('<II36x', 7, logo.SHA))

    def test_apply_reset(self):
        logo.change(self.root, self.dest, self.image)
        self.assertEqual((self.root/logo.INFO).read_bytes()[4], 1)
        self.assertEqual((self.dest/'mylogo_1x1.bmp').read_bytes(), self.image)
        self.assertEqual((self.root/logo.CHECK).read_bytes()[8:40], logo.hashlib.sha256(self.image).digest())
        logo.change(self.root, self.dest, None)
        self.assertEqual(list(self.dest.iterdir()), [])
        self.assertEqual((self.root/logo.INFO).read_bytes()[4], 0)
        self.assertEqual(logo.checksum(1,b'123456789')[:4], bytes.fromhex('2639f4cb'))

    def test_rollback(self):
        write = logo.variable
        def fail(path, data):
            if path.name == logo.INFO:
                raise PermissionError('immutable')
            write(path,data)
        with patch.object(logo,'variable',fail), self.assertRaises(PermissionError):
            logo.change(self.root,self.dest,self.image)
        self.assertEqual((self.root/logo.CHECK).read_bytes()[8:],bytes(36))
        self.assertFalse(list(self.dest.iterdir()))

    def test_invalid(self):
        with self.assertRaises(ValueError):
            logo.change(self.root, self.dest, self.image[:-1])
        self.dest.mkdir()
        (self.dest/'other.png').write_bytes(b'original')
        with self.assertRaises(ValueError):
            logo.change(self.root, self.dest, self.image)
        self.assertEqual((self.dest/'other.png').read_bytes(), b'original')


if __name__ == '__main__':
    unittest.main()
