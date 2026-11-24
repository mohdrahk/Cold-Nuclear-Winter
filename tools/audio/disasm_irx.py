"""Disassemble a PS2 IOP module (32-bit little-endian MIPS ELF).

    python disasm_irx.py RWA.IRX 0x77A38 [COUNT]

Maps the virtual address through the program headers and prints COUNT instructions (default
120). Needs capstone (`pip install capstone`).
"""
import struct
import sys

from capstone import Cs, CS_ARCH_MIPS, CS_MODE_MIPS32, CS_MODE_LITTLE_ENDIAN


def load(path):
    return open(path, "rb").read()


def vaddr_to_offset(data, vaddr):
    phoff = struct.unpack("<I", data[0x1C:0x20])[0]
    phentsize = struct.unpack("<H", data[0x2A:0x2C])[0]
    phnum = struct.unpack("<H", data[0x2C:0x2E])[0]
    for i in range(phnum):
        base = phoff + i * phentsize
        p_type, p_offset, p_vaddr, p_paddr, p_filesz = struct.unpack("<IIIII", data[base:base + 20])
        if p_type == 1 and p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    return None


def main():
    path, vaddr = sys.argv[1], int(sys.argv[2], 0)
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 120
    data = load(path)
    offset = vaddr_to_offset(data, vaddr)
    if offset is None:
        print("address not mapped")
        return 1
    md = Cs(CS_ARCH_MIPS, CS_MODE_MIPS32 | CS_MODE_LITTLE_ENDIAN)
    md.detail = False
    for insn in md.disasm(data[offset:offset + count * 4], vaddr):
        print(f"{insn.address:08x}: {insn.bytes.hex():8s} {insn.mnemonic:8s} {insn.op_str}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
