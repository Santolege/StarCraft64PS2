#!/usr/bin/env python3
"""Pure-Python PlayStation 2 bootable ISO9660 DVD builder for StarCraft 64 PS2."""
from __future__ import annotations

import pathlib
import struct
import time

SECTOR = 2048

def pad_sector(data: bytes) -> bytes:
    rem = len(data) % SECTOR
    return data if rem == 0 else data + b'\x00' * (SECTOR - rem)

def both16(v: int) -> bytes:
    return struct.pack('<H', v) + struct.pack('>H', v)

def both32(v: int) -> bytes:
    return struct.pack('<I', v) + struct.pack('>I', v)

def iso_date7() -> bytes:
    t = time.gmtime()
    return bytes([t.tm_year - 1900, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 0])

def iso_date17() -> bytes:
    return time.strftime('%Y%m%d%H%M%S00', time.gmtime()).encode('ascii') + b'\x00'

def dir_record(name: bytes, lba: int, size: int, is_dir: bool) -> bytes:
    flags = 0x02 if is_dir else 0x00
    rec_len = 33 + len(name) + (0 if (len(name) % 2 == 1) else 1)
    rec = bytearray()
    rec.append(rec_len)
    rec.append(0)
    rec += both32(lba)
    rec += both32(size)
    rec += iso_date7()
    rec.append(flags)
    rec.append(0)
    rec.append(0)
    rec += both16(1)
    rec.append(len(name))
    rec += name
    if len(rec) < rec_len:
        rec.append(0)
    return bytes(rec)

def build_ps2_iso(elf_path: pathlib.Path, rom_path: pathlib.Path, out_iso: pathlib.Path) -> None:
    system_cnf = (
        "BOOT2 = cdrom0:\\SC64_001.00;1\r\n"
        "VER = 1.00\r\n"
        "VMODE = NTSC\r\n"
    ).encode('ascii')

    elf_size = elf_path.stat().st_size
    rom_size = rom_path.stat().st_size

    # Layout:
    # 0..15:  System area (zeros)
    # 16:     Primary Volume Descriptor
    # 17:     Volume Descriptor Set Terminator
    # 18:     L-Path Table
    # 19:     M-Path Table
    # 20:     Root Directory (1 sector)
    # 21..:   Files (SYSTEM.CNF, SC64_001.00, SC64.Z64)
    lba_root = 20
    lba_cnf  = 21
    lba_elf  = lba_cnf + (len(system_cnf) + SECTOR - 1) // SECTOR
    lba_rom  = lba_elf + (elf_size + SECTOR - 1) // SECTOR
    total_sectors = lba_rom + (rom_size + SECTOR - 1) // SECTOR

    # Build root directory records (sorted alphabetically per ISO9660)
    root_dir = bytearray()
    root_dir += dir_record(b'\x00', lba_root, SECTOR, True)
    root_dir += dir_record(b'\x01', lba_root, SECTOR, True)
    files = [
        (b'SC64.Z64;1',    lba_rom, rom_size),
        (b'SC64_001.00;1', lba_elf, elf_size),
        (b'SYSTEM.CNF;1',  lba_cnf, len(system_cnf)),
    ]
    for name, lba, size in sorted(files, key=lambda x: x[0]):
        root_dir += dir_record(name, lba, size, False)
    assert len(root_dir) <= SECTOR
    root_sector = pad_sector(bytes(root_dir))

    # Path tables (root only)
    l_path = struct.pack('<BBIH', 1, 0, lba_root, 1) + b'\x00\x00'
    m_path = struct.pack('>BBIH', 1, 0, lba_root, 1) + b'\x00\x00'

    # Primary Volume Descriptor (sector 16)
    pvd = bytearray(SECTOR)
    pvd[0] = 1
    pvd[1:6] = b'CD001'
    pvd[6] = 1
    pvd[8:40]  = b'PLAYSTATION'.ljust(32, b' ')
    pvd[40:72] = b'STARCRAFT64_PS2'.ljust(32, b' ')
    pvd[80:88] = both32(total_sectors)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(SECTOR)
    pvd[132:140] = both32(len(l_path))
    struct.pack_into('<I', pvd, 140, 18)
    struct.pack_into('>I', pvd, 148, 19)
    root_rec = dir_record(b'\x00', lba_root, SECTOR, True)
    pvd[156:156 + len(root_rec)] = root_rec
    pvd[190:318] = b'STARCRAFT 64 PS2'.ljust(128, b' ')
    pvd[318:446] = b'STARCRAFT64-PS2'.ljust(128, b' ')
    pvd[446:574] = b'STARCRAFT64-PS2'.ljust(128, b' ')
    pvd[574:702] = b'STARCRAFT64-PS2'.ljust(128, b' ')
    pvd[813:830] = iso_date17()
    pvd[830:847] = iso_date17()
    pvd[847:864] = b'0000000000000000\x00'
    pvd[864:881] = b'0000000000000000\x00'
    pvd[881] = 1

    # Terminator (sector 17)
    vdst = bytearray(SECTOR)
    vdst[0] = 255
    vdst[1:6] = b'CD001'
    vdst[6] = 1

    out_iso.parent.mkdir(parents=True, exist_ok=True)
    with open(out_iso, 'wb') as f:
        f.write(b'\x00' * (16 * SECTOR))
        f.write(pvd)
        f.write(vdst)
        f.write(pad_sector(l_path))
        f.write(pad_sector(m_path))
        f.write(root_sector)
        f.write(pad_sector(system_cnf))
        f.write(pad_sector(elf_path.read_bytes()))
        # Stream ROM in 1 MiB chunks
        with open(rom_path, 'rb') as rf:
            while True:
                chunk = rf.read(1024 * 1024)
                if not chunk:
                    break
                f.write(chunk)
        rem = rom_size % SECTOR
        if rem:
            f.write(b'\x00' * (SECTOR - rem))

    print(f'Built PS2 ISO: {out_iso} ({out_iso.stat().st_size / 1024 / 1024:.2f} MiB, {total_sectors} sectors)')

if __name__ == '__main__':
    root = pathlib.Path(__file__).resolve().parents[1]
    build_ps2_iso(root / 'dist/STARCRAFT64.ELF', root / 'rom/starcraft64.z64', root / 'dist/StarCraft64_PS2.iso')
