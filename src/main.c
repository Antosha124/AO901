#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm.h"

/* Embedded Stage-1 RV32IMA + Zicsr + UART + SYSCON machine-code self-test */
static const uint32_t k_stage1_selftest[] = {
    0x00600293u, 0x00700313u, 0x026283b3u, 0x02a00e13u, 0x09c39a63u, 0x00500313u,
    0x0263ceb3u, 0x00800e13u, 0x09ce9263u, 0x12300293u, 0x34029073u, 0x34002373u,
    0x06629a63u, 0x800012b7u, 0x00a00313u, 0x0062a023u, 0x00500313u, 0x0062a3afu,
    0x00a00e13u, 0x05c39c63u, 0x1002a3afu, 0x00f00e13u, 0x05c39663u, 0x06300313u,
    0x1862a3afu, 0x04039063u, 0x0002a383u, 0x06300e13u, 0x03c39a63u, 0x00000297u,
    0x03428293u, 0x10000337u, 0x0002c383u, 0x00038863u, 0x00730023u, 0x00128293u,
    0xfe0008e3u, 0x11100337u, 0x000053b7u, 0x55538393u, 0x00732023u, 0x00100073u,
    0x43534952u, 0x4b4f5f56u, 0x0000000au
};

static uint8_t *read_entire_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (len <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)len;
    return buf;
}

static bool load_kernel_image(rv32_vm_t *vm, const char *path, uint32_t *out_entry, uint32_t *out_end_off) {
    size_t fsize = 0;
    uint8_t *data = read_entire_file(path, &fsize);
    if (!data) {
        fprintf(stderr, "Error: failed to read kernel image '%s'\n", path);
        return false;
    }

    /* Support minimal ELF32 RISC-V or raw flat Linux Image */
    if (fsize >= 52 && data[0] == 0x7Fu && data[1] == 'E' && data[2] == 'L' && data[3] == 'F' &&
        data[4] == 1u && data[5] == 1u) {
        uint16_t e_machine;
        uint32_t e_entry, e_phoff;
        uint16_t e_phentsize, e_phnum;
        memcpy(&e_machine, data + 18, 2);
        memcpy(&e_entry, data + 24, 4);
        memcpy(&e_phoff, data + 28, 4);
        memcpy(&e_phentsize, data + 42, 2);
        memcpy(&e_phnum, data + 44, 2);

        if (e_machine != 243u) {
            fprintf(stderr, "Error: ELF is not RISC-V (e_machine=%u)\n", e_machine);
            free(data);
            return false;
        }

        uint32_t max_off = 0;
        for (uint16_t i = 0; i < e_phnum; i++) {
            size_t ph_off = (size_t)e_phoff + (size_t)i * e_phentsize;
            if (ph_off + 32 > fsize) {
                break;
            }
            uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz;
            memcpy(&p_type, data + ph_off + 0, 4);
            memcpy(&p_offset, data + ph_off + 4, 4);
            memcpy(&p_vaddr, data + ph_off + 8, 4);
            memcpy(&p_paddr, data + ph_off + 12, 4);
            memcpy(&p_filesz, data + ph_off + 16, 4);
            memcpy(&p_memsz, data + ph_off + 20, 4);

            if (p_type != 1u || p_memsz == 0u) {
                continue;
            }
            uint32_t load_addr = p_paddr ? p_paddr : p_vaddr;
            if (!vm_ram_range_ok(vm, load_addr, p_memsz) || (size_t)p_offset + p_filesz > fsize) {
                fprintf(stderr, "Error: ELF segment at 0x%08x (size %u) out of RAM bounds\n",
                        load_addr, p_memsz);
                free(data);
                return false;
            }
            uint32_t off = load_addr - RV32_RAM_BASE;
            if (p_filesz > 0) {
                memcpy(vm->ram + off, data + p_offset, p_filesz);
            }
            if (off + p_memsz > max_off) {
                max_off = off + p_memsz;
            }
        }
        *out_entry = e_entry;
        *out_end_off = max_off;
        free(data);
        return true;
    }

    if (fsize > vm->ram_size) {
        fprintf(stderr, "Error: kernel image (%zu bytes) exceeds RAM size (%u bytes)\n",
                fsize, vm->ram_size);
        free(data);
        return false;
    }

    memcpy(vm->ram, data, fsize);
    *out_entry = RV32_RAM_BASE;
    *out_end_off = (uint32_t)fsize;
    free(data);
    return true;
}

static bool load_dtb_file(rv32_vm_t *vm, const char *path, uint32_t min_off, uint32_t *out_dtb_addr) {
    size_t dtb_size = 0;
    uint8_t *data = read_entire_file(path, &dtb_size);
    if (!data) {
        fprintf(stderr, "Error: failed to read DTB '%s'\n", path);
        return false;
    }
    if (dtb_size < 40 || dtb_size > vm->ram_size / 2u) {
        fprintf(stderr, "Error: invalid DTB size (%zu bytes)\n", dtb_size);
        free(data);
        return false;
    }

    /* Check FDT magic 0xd00dfeed big-endian */
    if (!(data[0] == 0xD0u && data[1] == 0x0Du && data[2] == 0xFEu && data[3] == 0xEDu)) {
        fprintf(stderr, "Error: '%s' does not have valid FDT magic (0xd00dfeed)\n", path);
        free(data);
        return false;
    }

    uint32_t reserve = ((uint32_t)dtb_size + 4095u) & ~4095u;
    if (reserve < 16384u) {
        reserve = 16384u;
    }
    if (reserve > vm->ram_size || vm->ram_size - reserve < min_off) {
        fprintf(stderr, "Error: not enough RAM to place DTB after kernel\n");
        free(data);
        return false;
    }

    uint32_t dtb_off = vm->ram_size - reserve;
    memcpy(vm->ram + dtb_off, data, dtb_size);
    *out_dtb_addr = RV32_RAM_BASE + dtb_off;
    free(data);
    return true;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "AO901 minivm - Native Windows RV32IMA RISC-V Linux Console VM\n"
            "Usage:\n"
            "  %s --kernel <Image> [--dtb <file.dtb>] [--mem <MB>]\n"
            "  %s --test\n"
            "\n"
            "Options:\n"
            "  --kernel, -k <path>   Path to RV32IMA Linux Image or ELF binary\n"
            "  --dtb,    -b <path>   Path to Flattened Device Tree (.dtb)\n"
            "  --mem,    -m <MB>     Guest RAM size in MiB (default: %u, range: 4..1024)\n"
            "  --test                Run built-in Stage-1 RV32IMA CPU + UART self-test\n"
            "  --help,   -h          Show this help message\n"
            "\n"
            "Console controls:\n"
            "  Ctrl-A followed by x  Exit the VM cleanly\n",
            prog, prog, RV32_DEFAULT_MEM_MB);
}

int main(int argc, char **argv) {
    const char *kernel_path = NULL;
    const char *dtb_path = NULL;
    uint32_t mem_mb = RV32_DEFAULT_MEM_MB;
    int run_selftest = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--kernel") == 0 || strcmp(arg, "-k") == 0) {
            if (++i >= argc) { fprintf(stderr, "Missing value for %s\n", arg); return 1; }
            kernel_path = argv[i];
        } else if (strcmp(arg, "--dtb") == 0 || strcmp(arg, "-b") == 0) {
            if (++i >= argc) { fprintf(stderr, "Missing value for %s\n", arg); return 1; }
            dtb_path = argv[i];
        } else if (strcmp(arg, "--mem") == 0 || strcmp(arg, "-m") == 0) {
            if (++i >= argc) { fprintf(stderr, "Missing value for %s\n", arg); return 1; }
            long v = strtol(argv[i], NULL, 10);
            if (v < 4 || v > 1024) {
                fprintf(stderr, "Error: --mem must be between 4 and 1024 MiB\n");
                return 1;
            }
            mem_mb = (uint32_t)v;
        } else if (strcmp(arg, "--test") == 0) {
            run_selftest = 1;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", arg);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (!run_selftest && !kernel_path) {
        print_usage(argv[0]);
        return 1;
    }

    rv32_vm_t vm;
    memset(&vm, 0, sizeof(vm));
    vm.ram_size = mem_mb * 1024u * 1024u;
    vm.ram = (uint8_t *)VirtualAlloc(NULL, vm.ram_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!vm.ram) {
        fprintf(stderr, "Error: VirtualAlloc failed for %u MiB RAM\n", mem_mb);
        return 1;
    }

    uint32_t entry_pc = RV32_RAM_BASE;
    uint32_t dtb_addr = 0;

    if (run_selftest) {
        memcpy(vm.ram, k_stage1_selftest, sizeof(k_stage1_selftest));
        vm.halt_on_bare_trap = 1;
    } else {
        uint32_t kernel_end_off = 0;
        if (!load_kernel_image(&vm, kernel_path, &entry_pc, &kernel_end_off)) {
            VirtualFree(vm.ram, 0, MEM_RELEASE);
            return 1;
        }
        if (dtb_path) {
            if (!load_dtb_file(&vm, dtb_path, kernel_end_off, &dtb_addr)) {
                VirtualFree(vm.ram, 0, MEM_RELEASE);
                return 1;
            }
        }
    }

    console_init();
    vm_devices_init(&vm);
    vm_cpu_reset(&vm, entry_pc, 0, dtb_addr);

    if (!run_selftest) {
        fprintf(stderr,
                "[minivm] AO901 RV32IMA VM started (%u MiB RAM, entry=0x%08x, dtb=0x%08x). Exit: Ctrl-A x\n",
                mem_mb, entry_pc, dtb_addr);
    }

    vm_cpu_run(&vm, 0);
    console_restore();

    int rc = vm.exit_code;
    VirtualFree(vm.ram, 0, MEM_RELEASE);
    return rc;
}
