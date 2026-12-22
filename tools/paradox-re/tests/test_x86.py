"""32-bit (x86) programs: loading, decoding, signatures and the capture check, on a small PE32 image
that this test writes itself."""
import struct
import unittest
from types import SimpleNamespace

import helpers  # noqa: F401  (puts paradox_re on the path)
from paradox_re.capture import check_site
from paradox_re.pe import PEError, PEImage, map_file_bytes
from paradox_re.sigdsl import STATUS_OK, resolve_entry
from paradox_re.sigmaker import make_signature
from paradox_re.sigmaker_index import decode, index, mask_insn

BASE = 0x400000
#   +0x00  push ebp; mov ebp, esp; sub esp, 0x3C     the capture site
#   +0x06  mov eax, [0x403010]                       an absolute address
#   +0x0B  inc dword [ecx + 0x4D4]
#   +0x11  push 0x403020                             an address as a number
#   +0x16  jne +0x01                                 a branch into the stolen bytes
#   +0x18  leave; ret
CODE = bytes.fromhex("5589E583EC3C" "A110304000" "FF81D4040000" "6820304000" "75E9" "C9C3")


def pe32(code: bytes = CODE, machine: int = 0x14C, magic: int = 0x10B) -> bytes:
    """A PE32 file with a .text section at RVA 0x1000 and an empty .data section at 0x3000."""
    text = (b"\x90" * 16 + code).ljust(0x200, b"\x90")
    opt = struct.pack("<HBBIIIIIIIIIHHHHHHIIIIHHIIIIII", magic, 0, 0, 0x200, 0x200, 0, 0x1010, 0x1000, 0x3000, BASE, 0x1000,
                      0x200, 4, 0, 0, 0, 4, 0, 0, 0x4000, 0x400, 0, 3, 0, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16) + b"\0" * 128
    head = b"MZ" + b"\0" * 58 + struct.pack("<I", 0x40) + b"PE\0\0"
    head += struct.pack("<HHIIIHH", machine, 2, 0x1234, 0, 0, len(opt), 0x102) + opt
    head += struct.pack("<8sIIIIIIHHI", b".text", 0x200, 0x1000, 0x200, 0x400, 0, 0, 0, 0, 0x60000020)
    head += struct.pack("<8sIIIIIIHHI", b".data", 0x100, 0x3000, 0x200, 0x600, 0, 0, 0, 0, 0xC0000040)
    return head.ljust(0x400, b"\0") + text + b"\0" * 0x200


def image(**kw) -> PEImage:
    return PEImage.from_mapped(map_file_bytes(pe32(**kw)))


class X86Tests(unittest.TestCase):
    def test_headers(self):
        img = image()
        self.assertEqual((img.bits, img.image_base, img.size_of_image, img.timestamp), (32, BASE, 0x4000, 0x1234))
        self.assertEqual([s.name for s in img.sections], [".text", ".data"])
        self.assertEqual(len(img.directories), 16)
        self.assertEqual(img.text(), (0x1000, 0x1200))
        self.assertEqual(img.functions(), [])
        for kw in ({"machine": 0x1C4}, {"magic": 0x20B}, {"machine": 0x8664}):
            with self.assertRaises(PEError):
                image(**kw)

    def test_decodes_as_32_bit(self):
        img = image(code=bytes.fromhex("4048FF41048B4104"))     # inc eax; dec eax; (prefixes in 64-bit code)
        self.assertEqual([decode(img, 0x1010 + o).text for o in (0, 1, 2)], ["inc eax", "dec eax", "inc dword ptr [ecx + 4]"])

    def test_addresses_are_wildcards(self):
        img = image()
        self.assertEqual(mask_insn(img, decode(img, 0x1016)), [0xA1, -1, -1, -1, -1])
        self.assertEqual(mask_insn(img, decode(img, 0x1021)), [0x68, -1, -1, -1, -1])
        self.assertEqual(mask_insn(img, decode(img, 0x101B)), [0xFF, 0x81, 0xD4, 0x04, 0, 0])

    def test_signature(self):
        img = image()
        c = make_signature(img, 0x101B, want="code")
        r = resolve_entry(c.to_entry("x"), img)
        self.assertEqual((r.status, r.result), (STATUS_OK, 0x101B))
        self.assertIsNotNone(index(img).function_bounds(0x101B))

    def test_capture_site(self):
        spec = lambda reg, code, n=6: SimpleNamespace(register=reg, steal=n, original=code[:n])
        errors, _warnings, listing = check_site(image(), 0x1010, spec("ecx", CODE))
        self.assertEqual([l.split(None, 1)[1] for l in listing], ["push ebp", "mov ebp, esp", "sub esp, 0x3c"])
        self.assertEqual(len(errors), 1)
        self.assertIn("lands inside the stolen bytes (+1)", errors[0])
        clean = CODE.replace(b"\x75\xE9", b"\x90\x90")
        self.assertEqual(check_site(image(code=clean), 0x1010, spec("ecx", clean))[0], [])
        self.assertEqual(check_site(image(code=clean), 0x1010, spec("rcx", clean))[0], ["a 32-bit game has no register rcx"])
        self.assertIn("ends inside an instruction", check_site(image(code=clean), 0x1010, spec("ecx", clean, 5))[0][0])


if __name__ == "__main__":
    unittest.main()
