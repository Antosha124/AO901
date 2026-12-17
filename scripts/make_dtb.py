#!/usr/bin/env python3
"""Pure-Python Flattened Device Tree (.dtb) builder for AO901 RV32IMA VM."""

import argparse
import os
import struct

FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_END = 9


class FdtBuilder:
    def __init__(self):
        self.struct_buf = bytearray()
        self.strings_buf = bytearray()
        self.string_offsets = {}

    def _align4(self, buf: bytearray) -> None:
        while len(buf) % 4 != 0:
            buf.append(0)

    def _intern_string(self, s: str) -> int:
        if s in self.string_offsets:
            return self.string_offsets[s]
        off = len(self.strings_buf)
        self.strings_buf.extend(s.encode("ascii") + b"\x00")
        self.string_offsets[s] = off
        return off

    def begin_node(self, name: str) -> None:
        self.struct_buf.extend(struct.pack(">I", FDT_BEGIN_NODE))
        self.struct_buf.extend(name.encode("ascii") + b"\x00")
        self._align4(self.struct_buf)

    def end_node(self) -> None:
        self.struct_buf.extend(struct.pack(">I", FDT_END_NODE))

    def prop_bytes(self, name: str, data: bytes) -> None:
        nameoff = self._intern_string(name)
        self.struct_buf.extend(struct.pack(">III", FDT_PROP, len(data), nameoff))
        self.struct_buf.extend(data)
        self._align4(self.struct_buf)

    def prop_empty(self, name: str) -> None:
        self.prop_bytes(name, b"")

    def prop_str(self, name: str, *values: str) -> None:
        payload = b"".join(v.encode("ascii") + b"\x00" for v in values)
        self.prop_bytes(name, payload)

    def prop_u32(self, name: str, *cells: int) -> None:
        payload = b"".join(struct.pack(">I", c & 0xFFFFFFFF) for c in cells)
        self.prop_bytes(name, payload)

    def build(self) -> bytes:
        struct_bytes = bytes(self.struct_buf) + struct.pack(">I", FDT_END)
        strings_bytes = bytes(self.strings_buf)

        header_size = 40
        rsvmap_size = 16  # single terminating (0, 0) entry
        off_mem_rsvmap = header_size
        off_dt_struct = off_mem_rsvmap + rsvmap_size
        off_dt_strings = off_dt_struct + len(struct_bytes)
        totalsize = off_dt_strings + len(strings_bytes)

        header = struct.pack(
            ">IIIIIIIIII",
            FDT_MAGIC,
            totalsize,
            off_dt_struct,
            off_dt_strings,
            off_mem_rsvmap,
            17,  # version
            16,  # last_comp_version
            0,   # boot_cpuid_phys
            len(strings_bytes),
            len(struct_bytes),
        )
        return header + (b"\x00" * rsvmap_size) + struct_bytes + strings_bytes


def build_rv32_dtb(mem_mb: int, bootargs: str) -> bytes:
    ram_bytes = mem_mb * 1024 * 1024
    usable_ram = ram_bytes - 16384  # reserve top 16 KiB for DTB

    fdt = FdtBuilder()
    fdt.begin_node("")
    fdt.prop_u32("#address-cells", 2)
    fdt.prop_u32("#size-cells", 2)
    fdt.prop_str("compatible", "riscv-minimal-nommu")
    fdt.prop_str("model", "riscv-minimal-nommu,ao901")

    fdt.begin_node("chosen")
    fdt.prop_str("bootargs", bootargs)
    fdt.end_node()

    fdt.begin_node("memory@80000000")
    fdt.prop_str("device_type", "memory")
    fdt.prop_u32("reg", 0, 0x80000000, 0, usable_ram)
    fdt.end_node()

    fdt.begin_node("cpus")
    fdt.prop_u32("#address-cells", 1)
    fdt.prop_u32("#size-cells", 0)
    fdt.prop_u32("timebase-frequency", 1000000)

    fdt.begin_node("cpu@0")
    fdt.prop_u32("phandle", 1)
    fdt.prop_str("device_type", "cpu")
    fdt.prop_u32("reg", 0)
    fdt.prop_str("status", "okay")
    fdt.prop_str("compatible", "riscv")
    fdt.prop_str("riscv,isa", "rv32ima")
    fdt.prop_str("mmu-type", "riscv,none")

    fdt.begin_node("interrupt-controller")
    fdt.prop_u32("#interrupt-cells", 1)
    fdt.prop_empty("interrupt-controller")
    fdt.prop_str("compatible", "riscv,cpu-intc")
    fdt.prop_u32("phandle", 2)
    fdt.end_node()
    fdt.end_node()

    fdt.begin_node("cpu-map")
    fdt.begin_node("cluster0")
    fdt.begin_node("core0")
    fdt.prop_u32("cpu", 1)
    fdt.end_node()
    fdt.end_node()
    fdt.end_node()
    fdt.end_node()

    fdt.begin_node("soc")
    fdt.prop_u32("#address-cells", 2)
    fdt.prop_u32("#size-cells", 2)
    fdt.prop_str("compatible", "simple-bus")
    fdt.prop_empty("ranges")

    fdt.begin_node("uart@10000000")
    fdt.prop_u32("clock-frequency", 0x01000000)
    fdt.prop_u32("reg", 0, 0x10000000, 0, 0x100)
    fdt.prop_str("compatible", "ns16850")
    fdt.end_node()

    fdt.begin_node("poweroff")
    fdt.prop_u32("value", 0x5555)
    fdt.prop_u32("offset", 0)
    fdt.prop_u32("regmap", 4)
    fdt.prop_str("compatible", "syscon-poweroff")
    fdt.end_node()

    fdt.begin_node("reboot")
    fdt.prop_u32("value", 0x7777)
    fdt.prop_u32("offset", 0)
    fdt.prop_u32("regmap", 4)
    fdt.prop_str("compatible", "syscon-reboot")
    fdt.end_node()

    fdt.begin_node("syscon@11100000")
    fdt.prop_u32("phandle", 4)
    fdt.prop_u32("reg", 0, 0x11100000, 0, 0x1000)
    fdt.prop_str("compatible", "syscon")
    fdt.end_node()

    fdt.begin_node("clint@11000000")
    fdt.prop_u32("interrupts-extended", 2, 3, 2, 7)
    fdt.prop_u32("reg", 0, 0x11000000, 0, 0x10000)
    fdt.prop_str("compatible", "sifive,clint0", "riscv,clint0")
    fdt.end_node()

    fdt.end_node()  # soc
    fdt.end_node()  # root
    return fdt.build()


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate RV32IMA DTB for AO901")
    parser.add_argument("--mem", type=int, default=64, help="Guest RAM in MiB (default: 64)")
    parser.add_argument(
        "--bootargs",
        default="earlycon=uart8250,mmio,0x10000000,1000000 console=ttyS0",
        help="Kernel bootargs string",
    )
    parser.add_argument("-o", "--output", default="guest/rv32.dtb", help="Output .dtb path")
    args = parser.parse_args()

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    blob = build_rv32_dtb(args.mem, args.bootargs)
    with open(args.output, "wb") as f:
        f.write(blob)
    print(f"[make_dtb] Wrote {args.output} ({len(blob)} bytes, mem={args.mem} MiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
