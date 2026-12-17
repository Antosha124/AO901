#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

#include "vm.h"

void vm_devices_init(rv32_vm_t *vm) {
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);

    vm->qpc_freq = (freq.QuadPart > 0) ? (uint64_t)freq.QuadPart : 1000000ULL;
    vm->qpc_start = (uint64_t)now.QuadPart;

    memset(&vm->uart, 0, sizeof(vm->uart));
    memset(&vm->clint, 0, sizeof(vm->clint));
    vm->clint.mtimecmp = UINT64_MAX;
}

void clint_refresh_irq(rv32_vm_t *vm) {
    if (vm->clint.mtime >= vm->clint.mtimecmp) {
        vm->mip |= MIP_MTIP;
    } else {
        vm->mip &= ~MIP_MTIP;
    }
}

void clint_sync_time(rv32_vm_t *vm) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t delta = (uint64_t)now.QuadPart - vm->qpc_start;
    uint64_t freq = vm->qpc_freq;
    /* 1 MHz timebase matching DTB timebase-frequency = 1000000 */
    vm->clint.mtime = (delta / freq) * 1000000ULL + ((delta % freq) * 1000000ULL) / freq;
    clint_refresh_irq(vm);
}

static uint32_t uart_read(rv32_vm_t *vm, uint32_t offset) {
    uint8_t dlab = (vm->uart.lcr & 0x80u) != 0;
    switch (offset) {
    case 0:
        if (dlab) {
            return vm->uart.dll;
        } else {
            uint8_t b = 0;
            if (console_rx_pop(&b)) {
                return b;
            }
            return 0;
        }
    case 1:
        return dlab ? vm->uart.dlm : vm->uart.ier;
    case 2: {
        uint8_t iir = 0x01u;
        if ((vm->uart.ier & 0x01u) && console_rx_available()) {
            iir = 0x04u;
        } else if (vm->uart.ier & 0x02u) {
            iir = 0x02u;
        }
        if (vm->uart.fcr & 0x01u) {
            iir |= 0xC0u;
        }
        return iir;
    }
    case 3:
        return vm->uart.lcr;
    case 4:
        return vm->uart.mcr;
    case 5:
        return 0x60u | (console_rx_available() ? 0x01u : 0x00u);
    case 6:
        return 0xB0u;
    case 7:
        return vm->uart.scr;
    default:
        return 0;
    }
}

static void uart_write(rv32_vm_t *vm, uint32_t offset, uint8_t val) {
    uint8_t dlab = (vm->uart.lcr & 0x80u) != 0;
    switch (offset) {
    case 0:
        if (dlab) {
            vm->uart.dll = val;
        } else {
            console_tx_byte(vm, val);
        }
        break;
    case 1:
        if (dlab) {
            vm->uart.dlm = val;
        } else {
            vm->uart.ier = val & 0x0Fu;
        }
        break;
    case 2:
        vm->uart.fcr = val;
        break;
    case 3:
        vm->uart.lcr = val;
        break;
    case 4:
        vm->uart.mcr = val;
        break;
    case 7:
        vm->uart.scr = val;
        break;
    default:
        break;
    }
}

bool vm_mem_read(rv32_vm_t *vm, uint32_t addr, uint32_t size, uint32_t *out_val) {
    if (vm_ram_range_ok(vm, addr, size)) {
        switch (size) {
        case 1: *out_val = vm_ram_read8(vm, addr); return true;
        case 2: *out_val = vm_ram_read16(vm, addr); return true;
        case 4: *out_val = vm_ram_read32(vm, addr); return true;
        default: return false;
        }
    }

    if (addr >= RV32_UART_BASE && addr - RV32_UART_BASE < RV32_UART_SIZE) {
        *out_val = uart_read(vm, addr - RV32_UART_BASE);
        return true;
    }

    if (addr >= RV32_CLINT_BASE && addr - RV32_CLINT_BASE < RV32_CLINT_SIZE) {
        uint32_t off = addr - RV32_CLINT_BASE;
        switch (off) {
        case 0x0000:
            *out_val = vm->clint.msip & 1u;
            return true;
        case 0x4000:
            *out_val = (uint32_t)vm->clint.mtimecmp;
            return true;
        case 0x4004:
            *out_val = (uint32_t)(vm->clint.mtimecmp >> 32);
            return true;
        case 0xBFF8:
            clint_sync_time(vm);
            *out_val = (uint32_t)vm->clint.mtime;
            return true;
        case 0xBFFC:
            clint_sync_time(vm);
            *out_val = (uint32_t)(vm->clint.mtime >> 32);
            return true;
        default:
            *out_val = 0;
            return true;
        }
    }

    if (addr >= RV32_SYSCON_BASE && addr - RV32_SYSCON_BASE < RV32_SYSCON_SIZE) {
        *out_val = 0;
        return true;
    }

    return false;
}

bool vm_mem_write(rv32_vm_t *vm, uint32_t addr, uint32_t size, uint32_t val) {
    if (vm_ram_range_ok(vm, addr, size)) {
        switch (size) {
        case 1: vm_ram_write8(vm, addr, (uint8_t)val); return true;
        case 2: vm_ram_write16(vm, addr, (uint16_t)val); return true;
        case 4: vm_ram_write32(vm, addr, val); return true;
        default: return false;
        }
    }

    if (addr >= RV32_UART_BASE && addr - RV32_UART_BASE < RV32_UART_SIZE) {
        uart_write(vm, addr - RV32_UART_BASE, (uint8_t)(val & 0xFFu));
        return true;
    }

    if (addr >= RV32_CLINT_BASE && addr - RV32_CLINT_BASE < RV32_CLINT_SIZE) {
        uint32_t off = addr - RV32_CLINT_BASE;
        switch (off) {
        case 0x0000:
            vm->clint.msip = val & 1u;
            if (vm->clint.msip) {
                vm->mip |= MIP_MSIP;
            } else {
                vm->mip &= ~MIP_MSIP;
            }
            return true;
        case 0x4000:
            vm->clint.mtimecmp = (vm->clint.mtimecmp & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
            clint_refresh_irq(vm);
            return true;
        case 0x4004:
            vm->clint.mtimecmp = (vm->clint.mtimecmp & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
            clint_refresh_irq(vm);
            return true;
        default:
            return true;
        }
    }

    if (addr >= RV32_SYSCON_BASE && addr - RV32_SYSCON_BASE < RV32_SYSCON_SIZE) {
        uint32_t off = addr - RV32_SYSCON_BASE;
        if (off == 0) {
            if (val == 0x5555u) {
                console_flush(vm);
                fprintf(stderr, "\n[minivm] Guest poweroff\n");
                vm->running = 0;
                vm->exit_code = 0;
            } else if (val == 0x7777u) {
                console_flush(vm);
                fprintf(stderr, "\n[minivm] Guest reboot\n");
                vm->running = 0;
                vm->exit_code = 0;
            }
        }
        return true;
    }

    return false;
}
