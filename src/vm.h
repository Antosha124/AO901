#ifndef AO901_VM_H
#define AO901_VM_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Physical memory map (compatible with riscv-minimal-nommu / QEMU virt conventions) */
#define RV32_RAM_BASE       0x80000000u
#define RV32_UART_BASE      0x10000000u
#define RV32_UART_SIZE      0x00000100u
#define RV32_CLINT_BASE     0x11000000u
#define RV32_CLINT_SIZE     0x00010000u
#define RV32_SYSCON_BASE    0x11100000u
#define RV32_SYSCON_SIZE    0x00001000u

/* Default memory & execution batching */
#define RV32_DEFAULT_MEM_MB 64u
#define RV32_BATCH_INSNS    1024u

/* Privilege modes */
#define RV32_PRIV_U         0u
#define RV32_PRIV_M         3u

/* mstatus bits */
#define MSTATUS_MIE         (1u << 3)
#define MSTATUS_MPIE        (1u << 7)
#define MSTATUS_MPP_SHIFT   11u
#define MSTATUS_MPP_MASK    (3u << MSTATUS_MPP_SHIFT)

/* mip / mie bits */
#define MIP_MSIP            (1u << 3)
#define MIP_MTIP            (1u << 7)
#define MIP_MEIP            (1u << 11)

/* Exception causes */
#define CAUSE_MISALIGNED_FETCH      0u
#define CAUSE_FETCH_ACCESS          1u
#define CAUSE_ILLEGAL_INSN          2u
#define CAUSE_BREAKPOINT            3u
#define CAUSE_MISALIGNED_LOAD       4u
#define CAUSE_LOAD_ACCESS           5u
#define CAUSE_MISALIGNED_STORE      6u
#define CAUSE_STORE_ACCESS          7u
#define CAUSE_ECALL_U               8u
#define CAUSE_ECALL_M               11u

/* Interrupt causes (without MSB) */
#define IRQ_M_SOFT                  3u
#define IRQ_M_TIMER                 7u
#define IRQ_M_EXT                   11u

typedef struct {
    uint8_t ier;
    uint8_t fcr;
    uint8_t lcr;
    uint8_t mcr;
    uint8_t scr;
    uint8_t dll;
    uint8_t dlm;
} uart16550_t;

typedef struct {
    uint32_t msip;
    uint64_t mtime;
    uint64_t mtimecmp;
} clint_t;

typedef struct {
    uint8_t *ram;
    uint32_t ram_size;

    /* Integer register file & PC */
    uint32_t regs[32];
    uint32_t pc;
    uint32_t priv;

    /* M-mode CSRs */
    uint32_t mstatus;
    uint32_t mstatush;
    uint32_t misa;
    uint32_t mie;
    uint32_t mtvec;
    uint32_t mcounteren;
    uint32_t mscratch;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t mip;
    uint64_t cycle;
    uint64_t instret;

    /* LR/SC reservation */
    uint32_t lr_addr;
    int lr_valid;

    /* Execution & lifecycle state */
    int wfi;
    int running;
    int exit_code;
    int halt_on_bare_trap;
    uint8_t tx_buf[256];
    uint32_t tx_len;

    /* Devices */
    uart16550_t uart;
    clint_t clint;

    /* Host high-resolution timer state */
    uint64_t qpc_freq;
    uint64_t qpc_start;
} rv32_vm_t;

/* Inline RAM bounds check and fast little-endian RAM accessors */
static inline bool vm_ram_range_ok(const rv32_vm_t *vm, uint32_t addr, uint32_t size) {
    uint32_t off = addr - RV32_RAM_BASE;
    return off <= vm->ram_size && size <= vm->ram_size - off;
}

static inline uint8_t vm_ram_read8(const rv32_vm_t *vm, uint32_t addr) {
    return vm->ram[addr - RV32_RAM_BASE];
}

static inline uint16_t vm_ram_read16(const rv32_vm_t *vm, uint32_t addr) {
    uint16_t v;
    memcpy(&v, vm->ram + (addr - RV32_RAM_BASE), sizeof(v));
    return v;
}

static inline uint32_t vm_ram_read32(const rv32_vm_t *vm, uint32_t addr) {
    uint32_t v;
    memcpy(&v, vm->ram + (addr - RV32_RAM_BASE), sizeof(v));
    return v;
}

static inline void vm_ram_write8(rv32_vm_t *vm, uint32_t addr, uint8_t val) {
    vm->ram[addr - RV32_RAM_BASE] = val;
}

static inline void vm_ram_write16(rv32_vm_t *vm, uint32_t addr, uint16_t val) {
    memcpy(vm->ram + (addr - RV32_RAM_BASE), &val, sizeof(val));
}

static inline void vm_ram_write32(rv32_vm_t *vm, uint32_t addr, uint32_t val) {
    memcpy(vm->ram + (addr - RV32_RAM_BASE), &val, sizeof(val));
}

/* Console subsystem (src/console.c) */
void console_init(void);
void console_restore(void);
int  console_rx_available(void);
int  console_rx_pop(uint8_t *out_byte);
void console_tx_byte(rv32_vm_t *vm, uint8_t byte);
void console_flush(rv32_vm_t *vm);
int  console_exit_requested(void);
void console_sleep_ms(uint32_t ms);

/* MMIO & timer subsystem (src/mmio.c) */
void vm_devices_init(rv32_vm_t *vm);
void clint_sync_time(rv32_vm_t *vm);
void clint_refresh_irq(rv32_vm_t *vm);
bool vm_mem_read(rv32_vm_t *vm, uint32_t addr, uint32_t size, uint32_t *out_val);
bool vm_mem_write(rv32_vm_t *vm, uint32_t addr, uint32_t size, uint32_t val);

/* CPU core (src/cpu.c) */
void vm_cpu_reset(rv32_vm_t *vm, uint32_t entry_pc, uint32_t hart_id, uint32_t dtb_addr);
void vm_cpu_run(rv32_vm_t *vm, uint64_t max_insns);

#endif /* AO901_VM_H */
