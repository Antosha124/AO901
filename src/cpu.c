#include <stdio.h>
#include <stdlib.h>

#include "vm.h"

static inline int32_t sext(uint32_t val, int bits) {
    uint32_t shift = (uint32_t)(32 - bits);
    return (int32_t)(val << shift) >> shift;
}

static inline uint32_t imm_i(uint32_t insn) {
    return (uint32_t)((int32_t)insn >> 20);
}

static inline uint32_t imm_s(uint32_t insn) {
    uint32_t imm = ((insn >> 7) & 0x1Fu) | (((insn >> 25) & 0x7Fu) << 5);
    return (uint32_t)sext(imm, 12);
}

static inline uint32_t imm_b(uint32_t insn) {
    uint32_t imm = (((insn >> 8) & 0x0Fu) << 1)
                 | (((insn >> 25) & 0x3Fu) << 5)
                 | (((insn >> 7) & 0x01u) << 11)
                 | (((insn >> 31) & 0x01u) << 12);
    return (uint32_t)sext(imm, 13);
}

static inline uint32_t imm_u(uint32_t insn) {
    return insn & 0xFFFFF000u;
}

static inline uint32_t imm_j(uint32_t insn) {
    uint32_t imm = (((insn >> 21) & 0x3FFu) << 1)
                 | (((insn >> 20) & 0x001u) << 11)
                 | (((insn >> 12) & 0x0FFu) << 12)
                 | (((insn >> 31) & 0x001u) << 20);
    return (uint32_t)sext(imm, 21);
}

static void take_trap(rv32_vm_t *vm, uint32_t epc, uint32_t cause, uint32_t tval, int is_interrupt) {
    if (!is_interrupt && vm->halt_on_bare_trap && (vm->mtvec & ~3u) == 0u) {
        console_flush(vm);
        if (cause == CAUSE_BREAKPOINT) {
            vm->running = 0;
            vm->exit_code = 0;
            return;
        }
        fprintf(stderr,
                "\n[minivm] Unhandled trap at pc=0x%08x cause=%u mtval=0x%08x\n",
                epc, cause, tval);
        vm->running = 0;
        vm->exit_code = 1;
        return;
    }

    vm->mepc = epc;
    vm->mcause = is_interrupt ? (0x80000000u | cause) : cause;
    vm->mtval = tval;

    uint32_t mie_bit = (vm->mstatus & MSTATUS_MIE) ? 1u : 0u;
    vm->mstatus = (vm->mstatus & ~(MSTATUS_MIE | MSTATUS_MPIE | MSTATUS_MPP_MASK))
                | (mie_bit << 7)
                | ((vm->priv & 3u) << MSTATUS_MPP_SHIFT);

    vm->priv = RV32_PRIV_M;
    vm->lr_valid = 0;
    vm->wfi = 0;

    uint32_t base = vm->mtvec & ~3u;
    if (is_interrupt && (vm->mtvec & 3u) == 1u) {
        vm->pc = base + 4u * cause;
    } else {
        vm->pc = base;
    }
}

static bool csr_read(rv32_vm_t *vm, uint32_t csr, uint32_t *out_val) {
    switch (csr) {
    case 0x300: *out_val = vm->mstatus; return true;
    case 0x301: *out_val = vm->misa; return true;
    case 0x304: *out_val = vm->mie; return true;
    case 0x305: *out_val = vm->mtvec; return true;
    case 0x306: *out_val = vm->mcounteren; return true;
    case 0x30A: *out_val = 0; return true; /* menvcfg */
    case 0x310: *out_val = vm->mstatush; return true;
    case 0x31A: *out_val = 0; return true; /* menvcfgh */
    case 0x320: *out_val = 0; return true; /* mcountinhibit */
    case 0x340: *out_val = vm->mscratch; return true;
    case 0x341: *out_val = vm->mepc; return true;
    case 0x342: *out_val = vm->mcause; return true;
    case 0x343: *out_val = vm->mtval; return true;
    case 0x344: *out_val = vm->mip; return true;
    case 0xB00: *out_val = (uint32_t)vm->cycle; return true;
    case 0xB80: *out_val = (uint32_t)(vm->cycle >> 32); return true;
    case 0xB02: *out_val = (uint32_t)vm->instret; return true;
    case 0xB82: *out_val = (uint32_t)(vm->instret >> 32); return true;
    case 0xC00:
    case 0xC80:
    case 0xC01:
    case 0xC81:
    case 0xC02:
    case 0xC82: {
        uint32_t bit = 1u << (csr & 0x1Fu);
        if (vm->priv < RV32_PRIV_M && !(vm->mcounteren & bit)) {
            return false;
        }
        switch (csr) {
        case 0xC00: *out_val = (uint32_t)vm->cycle; return true;
        case 0xC80: *out_val = (uint32_t)(vm->cycle >> 32); return true;
        case 0xC01: clint_sync_time(vm); *out_val = (uint32_t)vm->clint.mtime; return true;
        case 0xC81: clint_sync_time(vm); *out_val = (uint32_t)(vm->clint.mtime >> 32); return true;
        case 0xC02: *out_val = (uint32_t)vm->instret; return true;
        case 0xC82: *out_val = (uint32_t)(vm->instret >> 32); return true;
        default: return false;
        }
    }
    case 0xF11: *out_val = 0; return true; /* mvendorid */
    case 0xF12: *out_val = 0; return true; /* marchid */
    case 0xF13: *out_val = 0; return true; /* mimpid */
    case 0xF14: *out_val = 0; return true; /* mhartid */
    default:
        return false;
    }
}

static bool csr_write(rv32_vm_t *vm, uint32_t csr, uint32_t val) {
    switch (csr) {
    case 0x300: {
        uint32_t masked = val & 0x007FFFFFu;
        uint32_t mpp = (masked & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
        if (mpp != RV32_PRIV_M) {
            masked &= ~MSTATUS_MPP_MASK;
        }
        vm->mstatus = masked;
        return true;
    }
    case 0x301:
        /* misa is fixed RV32IMA+U */
        return true;
    case 0x304:
        vm->mie = val & (MIP_MSIP | MIP_MTIP | MIP_MEIP);
        return true;
    case 0x305:
        vm->mtvec = (val & 3u) <= 1u ? val : (val & ~3u);
        return true;
    case 0x306:
        vm->mcounteren = val & 0x7u;
        return true;
    case 0x30A:
    case 0x310:
    case 0x31A:
    case 0x320:
        return true;
    case 0x340:
        vm->mscratch = val;
        return true;
    case 0x341:
        vm->mepc = val & ~3u;
        return true;
    case 0x342:
        vm->mcause = val;
        return true;
    case 0x343:
        vm->mtval = val;
        return true;
    case 0x344:
        /* Only software interrupt pending bit is writable in mip; MTIP is HW-driven */
        vm->mip = (vm->mip & ~MIP_MSIP) | (val & MIP_MSIP);
        return true;
    default:
        return false;
    }
}

static bool exec_csr(rv32_vm_t *vm, uint32_t insn, uint32_t pc) {
    uint32_t rd = (insn >> 7) & 0x1Fu;
    uint32_t funct3 = (insn >> 12) & 0x07u;
    uint32_t rs1 = (insn >> 15) & 0x1Fu;
    uint32_t csr = (insn >> 20) & 0xFFFu;

    uint32_t req_priv = (csr >> 8) & 0x03u;
    if (vm->priv < req_priv) {
        take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
        return false;
    }

    int is_imm = (funct3 & 0x04u) != 0;
    uint32_t src_val = is_imm ? rs1 : vm->regs[rs1];
    uint32_t op = funct3 & 0x03u;
    int do_write = (op == 1u) || (rs1 != 0u);

    if (do_write && ((csr >> 10) & 0x03u) == 0x03u) {
        take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
        return false;
    }

    uint32_t old_val = 0;
    if (op != 1u || rd != 0u) {
        if (!csr_read(vm, csr, &old_val)) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return false;
        }
    } else {
        /* CSRRW with rd == 0 still checks CSR existence */
        uint32_t dummy = 0;
        if (!csr_read(vm, csr, &dummy)) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return false;
        }
    }

    if (do_write) {
        uint32_t new_val = old_val;
        switch (op) {
        case 1: new_val = src_val; break;
        case 2: new_val = old_val | src_val; break;
        case 3: new_val = old_val & ~src_val; break;
        default:
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return false;
        }
        if (!csr_write(vm, csr, new_val)) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return false;
        }
    }

    if (rd != 0u) {
        vm->regs[rd] = old_val;
    }
    return true;
}

static bool check_and_deliver_interrupts(rv32_vm_t *vm) {
    uint32_t pending = vm->mip & vm->mie;
    if (!pending) {
        return false;
    }
    vm->wfi = 0;
    if (vm->priv == RV32_PRIV_M && !(vm->mstatus & MSTATUS_MIE)) {
        return false;
    }

    uint32_t cause;
    if (pending & MIP_MEIP) {
        cause = IRQ_M_EXT;
    } else if (pending & MIP_MSIP) {
        cause = IRQ_M_SOFT;
    } else if (pending & MIP_MTIP) {
        cause = IRQ_M_TIMER;
    } else {
        return false;
    }

    take_trap(vm, vm->pc, cause, 0, 1);
    return true;
}

static inline void step_one(rv32_vm_t *vm) {
    uint32_t pc = vm->pc;
    uint32_t pc_off = pc - RV32_RAM_BASE;
    if ((pc & 3u) != 0u) {
        take_trap(vm, pc, CAUSE_MISALIGNED_FETCH, pc, 0);
        return;
    }
    if (pc_off > vm->ram_size - 4u) {
        take_trap(vm, pc, CAUSE_FETCH_ACCESS, pc, 0);
        return;
    }

    uint32_t insn = vm_ram_read32(vm, pc);
    uint32_t opcode = insn & 0x7Fu;
    uint32_t rd = (insn >> 7) & 0x1Fu;
    uint32_t funct3 = (insn >> 12) & 0x07u;
    uint32_t rs1 = (insn >> 15) & 0x1Fu;
    uint32_t rs2 = (insn >> 20) & 0x1Fu;
    uint32_t funct7 = (insn >> 25) & 0x7Fu;
    uint32_t next_pc = pc + 4u;

    vm->cycle++;
    vm->instret++;

    switch (opcode) {
    case 0x37: /* LUI */
        if (rd) vm->regs[rd] = imm_u(insn);
        break;

    case 0x17: /* AUIPC */
        if (rd) vm->regs[rd] = pc + imm_u(insn);
        break;

    case 0x6F: { /* JAL */
        uint32_t target = pc + imm_j(insn);
        if (target & 3u) {
            take_trap(vm, pc, CAUSE_MISALIGNED_FETCH, target, 0);
            return;
        }
        if (rd) vm->regs[rd] = next_pc;
        next_pc = target;
        break;
    }

    case 0x67: { /* JALR */
        if (funct3 != 0u) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        uint32_t target = (vm->regs[rs1] + imm_i(insn)) & ~1u;
        if (target & 3u) {
            take_trap(vm, pc, CAUSE_MISALIGNED_FETCH, target, 0);
            return;
        }
        if (rd) vm->regs[rd] = next_pc;
        next_pc = target;
        break;
    }

    case 0x63: { /* BRANCH */
        uint32_t v1 = vm->regs[rs1];
        uint32_t v2 = vm->regs[rs2];
        int take = 0;
        switch (funct3) {
        case 0: take = (v1 == v2); break;
        case 1: take = (v1 != v2); break;
        case 4: take = ((int32_t)v1 < (int32_t)v2); break;
        case 5: take = ((int32_t)v1 >= (int32_t)v2); break;
        case 6: take = (v1 < v2); break;
        case 7: take = (v1 >= v2); break;
        default:
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        if (take) {
            uint32_t target = pc + imm_b(insn);
            if (target & 3u) {
                take_trap(vm, pc, CAUSE_MISALIGNED_FETCH, target, 0);
                return;
            }
            next_pc = target;
        }
        break;
    }

    case 0x03: { /* LOAD */
        uint32_t addr = vm->regs[rs1] + imm_i(insn);
        uint32_t size;
        switch (funct3) {
        case 0: case 4: size = 1; break;
        case 1: case 5: size = 2; break;
        case 2:         size = 4; break;
        default:
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }

        uint32_t val = 0;
        uint32_t off = addr - RV32_RAM_BASE;
        if (off <= vm->ram_size - size) {
            if (size == 1) val = vm->ram[off];
            else if (size == 2) { uint16_t t; memcpy(&t, vm->ram + off, 2); val = t; }
            else { memcpy(&val, vm->ram + off, 4); }
        } else if (!vm_mem_read(vm, addr, size, &val)) {
            take_trap(vm, pc, CAUSE_LOAD_ACCESS, addr, 0);
            return;
        }

        if (rd) {
            switch (funct3) {
            case 0: vm->regs[rd] = (uint32_t)sext(val, 8); break;
            case 1: vm->regs[rd] = (uint32_t)sext(val, 16); break;
            case 2: vm->regs[rd] = val; break;
            case 4: vm->regs[rd] = val & 0xFFu; break;
            case 5: vm->regs[rd] = val & 0xFFFFu; break;
            default: break;
            }
        }
        break;
    }

    case 0x23: { /* STORE */
        uint32_t addr = vm->regs[rs1] + imm_s(insn);
        uint32_t val = vm->regs[rs2];
        uint32_t size;
        switch (funct3) {
        case 0: size = 1; break;
        case 1: size = 2; break;
        case 2: size = 4; break;
        default:
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }

        uint32_t off = addr - RV32_RAM_BASE;
        if (off <= vm->ram_size - size) {
            if (size == 1) vm->ram[off] = (uint8_t)val;
            else if (size == 2) { uint16_t t = (uint16_t)val; memcpy(vm->ram + off, &t, 2); }
            else { memcpy(vm->ram + off, &val, 4); }
        } else if (!vm_mem_write(vm, addr, size, val)) {
            take_trap(vm, pc, CAUSE_STORE_ACCESS, addr, 0);
            return;
        }
        break;
    }

    case 0x13: { /* OP-IMM */
        uint32_t v1 = vm->regs[rs1];
        uint32_t imm = imm_i(insn);
        uint32_t shamt = (insn >> 20) & 0x1Fu;
        uint32_t res = 0;

        switch (funct3) {
        case 0: res = v1 + imm; break;
        case 2: res = ((int32_t)v1 < (int32_t)imm) ? 1u : 0u; break;
        case 3: res = (v1 < imm) ? 1u : 0u; break;
        case 4: res = v1 ^ imm; break;
        case 6: res = v1 | imm; break;
        case 7: res = v1 & imm; break;
        case 1:
            if (funct7 != 0x00u) {
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
            res = v1 << shamt;
            break;
        case 5:
            if (funct7 == 0x00u) {
                res = v1 >> shamt;
            } else if (funct7 == 0x20u) {
                res = (uint32_t)((int32_t)v1 >> shamt);
            } else {
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
            break;
        default:
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        if (rd) vm->regs[rd] = res;
        break;
    }

    case 0x33: { /* OP (RV32I + M) */
        uint32_t v1 = vm->regs[rs1];
        uint32_t v2 = vm->regs[rs2];
        uint32_t res = 0;

        if (funct7 == 0x00u) {
            switch (funct3) {
            case 0: res = v1 + v2; break;
            case 1: res = v1 << (v2 & 0x1Fu); break;
            case 2: res = ((int32_t)v1 < (int32_t)v2) ? 1u : 0u; break;
            case 3: res = (v1 < v2) ? 1u : 0u; break;
            case 4: res = v1 ^ v2; break;
            case 5: res = v1 >> (v2 & 0x1Fu); break;
            case 6: res = v1 | v2; break;
            case 7: res = v1 & v2; break;
            default:
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
        } else if (funct7 == 0x20u) {
            if (funct3 == 0u) {
                res = v1 - v2;
            } else if (funct3 == 5u) {
                res = (uint32_t)((int32_t)v1 >> (v2 & 0x1Fu));
            } else {
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
        } else if (funct7 == 0x01u) { /* M extension */
            int32_t s1 = (int32_t)v1;
            int32_t s2 = (int32_t)v2;
            switch (funct3) {
            case 0: /* MUL */
                res = (uint32_t)(v1 * v2);
                break;
            case 1: /* MULH */
                res = (uint32_t)(((int64_t)s1 * (int64_t)s2) >> 32);
                break;
            case 2: /* MULHSU */
                res = (uint32_t)(((int64_t)s1 * (int64_t)(uint64_t)v2) >> 32);
                break;
            case 3: /* MULHU */
                res = (uint32_t)(((uint64_t)v1 * (uint64_t)v2) >> 32);
                break;
            case 4: /* DIV */
                if (s2 == 0) res = 0xFFFFFFFFu;
                else if (s1 == INT32_MIN && s2 == -1) res = (uint32_t)INT32_MIN;
                else res = (uint32_t)(s1 / s2);
                break;
            case 5: /* DIVU */
                res = (v2 == 0u) ? 0xFFFFFFFFu : (v1 / v2);
                break;
            case 6: /* REM */
                if (s2 == 0) res = v1;
                else if (s1 == INT32_MIN && s2 == -1) res = 0u;
                else res = (uint32_t)(s1 % s2);
                break;
            case 7: /* REMU */
                res = (v2 == 0u) ? v1 : (v1 % v2);
                break;
            default:
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
        } else {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        if (rd) vm->regs[rd] = res;
        break;
    }

    case 0x0F: /* FENCE / FENCE.I */
        if (funct3 != 0u && funct3 != 1u) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        break;

    case 0x2F: { /* AMO (A extension) */
        if (funct3 != 2u) {
            take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
            return;
        }
        uint32_t funct5 = insn >> 27;
        uint32_t addr = vm->regs[rs1];
        if (addr & 3u) {
            uint32_t cause = (funct5 == 0x02u) ? CAUSE_MISALIGNED_LOAD : CAUSE_MISALIGNED_STORE;
            take_trap(vm, pc, cause, addr, 0);
            return;
        }

        if (funct5 == 0x02u) { /* LR.W */
            if (rs2 != 0u) {
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
            uint32_t val = 0;
            if (!vm_mem_read(vm, addr, 4, &val)) {
                take_trap(vm, pc, CAUSE_LOAD_ACCESS, addr, 0);
                return;
            }
            vm->lr_addr = addr;
            vm->lr_valid = 1;
            if (rd) vm->regs[rd] = val;
        } else if (funct5 == 0x03u) { /* SC.W */
            int ok = vm->lr_valid && (vm->lr_addr == addr);
            vm->lr_valid = 0;
            if (ok) {
                if (!vm_mem_write(vm, addr, 4, vm->regs[rs2])) {
                    take_trap(vm, pc, CAUSE_STORE_ACCESS, addr, 0);
                    return;
                }
                if (rd) vm->regs[rd] = 0u;
            } else {
                if (rd) vm->regs[rd] = 1u;
            }
        } else {
            uint32_t old_val = 0;
            if (!vm_mem_read(vm, addr, 4, &old_val)) {
                take_trap(vm, pc, CAUSE_STORE_ACCESS, addr, 0);
                return;
            }
            uint32_t v2 = vm->regs[rs2];
            uint32_t new_val = old_val;
            switch (funct5) {
            case 0x00: new_val = old_val + v2; break; /* AMOADD.W */
            case 0x01: new_val = v2; break;           /* AMOSWAP.W */
            case 0x04: new_val = old_val ^ v2; break; /* AMOXOR.W */
            case 0x08: new_val = old_val | v2; break; /* AMOOR.W */
            case 0x0C: new_val = old_val & v2; break; /* AMOAND.W */
            case 0x10: new_val = ((int32_t)old_val < (int32_t)v2) ? old_val : v2; break; /* AMOMIN.W */
            case 0x14: new_val = ((int32_t)old_val > (int32_t)v2) ? old_val : v2; break; /* AMOMAX.W */
            case 0x18: new_val = (old_val < v2) ? old_val : v2; break; /* AMOMINU.W */
            case 0x1C: new_val = (old_val > v2) ? old_val : v2; break; /* AMOMAXU.W */
            default:
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
            if (!vm_mem_write(vm, addr, 4, new_val)) {
                take_trap(vm, pc, CAUSE_STORE_ACCESS, addr, 0);
                return;
            }
            if (rd) vm->regs[rd] = old_val;
        }
        break;
    }

    case 0x73: /* SYSTEM */
        if (funct3 == 0u) {
            if (insn == 0x00000073u) { /* ECALL */
                uint32_t cause = (vm->priv == RV32_PRIV_M) ? CAUSE_ECALL_M : CAUSE_ECALL_U;
                take_trap(vm, pc, cause, 0, 0);
                return;
            } else if (insn == 0x00100073u) { /* EBREAK */
                take_trap(vm, pc, CAUSE_BREAKPOINT, pc, 0);
                return;
            } else if (insn == 0x30200073u) { /* MRET */
                if (vm->priv != RV32_PRIV_M) {
                    take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                    return;
                }
                uint32_t mpp = (vm->mstatus & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
                uint32_t mpie = (vm->mstatus & MSTATUS_MPIE) ? 1u : 0u;
                vm->mstatus = (vm->mstatus & ~(MSTATUS_MIE | MSTATUS_MPIE | MSTATUS_MPP_MASK))
                            | (mpie << 3)
                            | MSTATUS_MPIE;
                vm->priv = (mpp == RV32_PRIV_M) ? RV32_PRIV_M : RV32_PRIV_U;
                vm->lr_valid = 0;
                vm->pc = vm->mepc;
                return;
            } else if (insn == 0x10500073u) { /* WFI */
                if (vm->priv != RV32_PRIV_M) {
                    take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                    return;
                }
                vm->pc = next_pc;
                if (!(vm->mip & vm->mie)) {
                    vm->wfi = 1;
                }
                return;
            } else {
                take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
                return;
            }
        } else {
            if (!exec_csr(vm, insn, pc)) {
                return;
            }
        }
        break;

    default:
        take_trap(vm, pc, CAUSE_ILLEGAL_INSN, insn, 0);
        return;
    }

    vm->regs[0] = 0;
    vm->pc = next_pc;
}

void vm_cpu_reset(rv32_vm_t *vm, uint32_t entry_pc, uint32_t hart_id, uint32_t dtb_addr) {
    memset(vm->regs, 0, sizeof(vm->regs));
    vm->pc = entry_pc;
    vm->priv = RV32_PRIV_M;

    vm->regs[10] = hart_id;  /* a0 */
    vm->regs[11] = dtb_addr; /* a1 */

    vm->mstatus = 0x00001800u; /* MPP = M */
    vm->mstatush = 0;
    vm->misa = 0x40101101u;    /* RV32IMA + U */
    vm->mie = 0;
    vm->mtvec = 0;
    vm->mcounteren = 0;
    vm->mscratch = 0;
    vm->mepc = 0;
    vm->mcause = 0;
    vm->mtval = 0;
    vm->mip = 0;
    vm->cycle = 0;
    vm->instret = 0;

    vm->lr_addr = 0;
    vm->lr_valid = 0;
    vm->wfi = 0;
    vm->running = 1;
    vm->exit_code = 0;
}

void vm_cpu_run(rv32_vm_t *vm, uint64_t max_insns) {
    uint64_t executed = 0;

    while (vm->running) {
        if (console_exit_requested()) {
            console_flush(vm);
            fprintf(stderr, "\n[minivm] Exit requested (Ctrl-A x)\n");
            vm->running = 0;
            vm->exit_code = 0;
            break;
        }

        clint_sync_time(vm);
        check_and_deliver_interrupts(vm);
        if (!vm->running) {
            break;
        }

        if (vm->wfi) {
            console_flush(vm);
            if (!(vm->mip & vm->mie)) {
                console_sleep_ms(1);
            }
            continue;
        }

        uint32_t batch = RV32_BATCH_INSNS;
        if (max_insns > 0) {
            uint64_t rem = max_insns - executed;
            if (rem == 0) {
                break;
            }
            if (rem < batch) {
                batch = (uint32_t)rem;
            }
        }

        for (uint32_t i = 0; i < batch && vm->running && !vm->wfi; i++) {
            step_one(vm);
            executed++;
        }

        console_flush(vm);
    }

    console_flush(vm);
}
