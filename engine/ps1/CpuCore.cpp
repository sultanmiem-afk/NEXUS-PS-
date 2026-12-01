#include "CpuCore.hpp"

#include <limits>

namespace nexus::ps1 {
namespace {
constexpr std::uint32_t sign_extend8(std::uint8_t v) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(v)));
}
constexpr std::uint32_t sign_extend16(std::uint16_t v) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(v)));
}
constexpr std::uint32_t arithmetic_shift_right(std::uint32_t value, unsigned amount) noexcept {
    amount &= 31u;
    if (amount == 0u) return value;
    const std::uint32_t shifted = value >> amount;
    return (value & 0x80000000u) != 0u
        ? shifted | (0xFFFFFFFFu << (32u - amount))
        : shifted;
}
}

void CpuCore::reset(std::uint32_t reset_vector) noexcept {
    state_.reset(reset_vector);
    cop0_.reset();
    gte_.reset();
    in_delay_slot_ = false;
    pending_load_valid_ = false;
    pending_load_register_ = 0;
    pending_load_value_ = 0;
}

void CpuCore::write_reg(std::uint32_t index, std::uint32_t value) noexcept {
    if (index != 0) state_.gpr[index & 31u] = value;
    state_.gpr[0] = 0;
}

void CpuCore::schedule_load(std::uint32_t index, std::uint32_t value) noexcept {
    pending_load_valid_ = index != 0;
    pending_load_register_ = index & 31u;
    pending_load_value_ = value;
}

void CpuCore::commit_pending_load() noexcept {
    if (pending_load_valid_ && pending_load_register_ != 0)
        state_.gpr[pending_load_register_] = pending_load_value_;
    pending_load_valid_ = false;
    pending_load_register_ = 0;
    pending_load_value_ = 0;
    state_.gpr[0] = 0;
}

void CpuCore::branch(std::uint32_t target) noexcept {
    // state_.pc already points at the delay-slot instruction.
    state_.next_pc = target;
}

CpuStepResult CpuCore::step() {
    CpuStepResult result{};
    result.instruction_pc = state_.pc;

    // Interrupts are sampled at instruction boundaries before fetching the next instruction.
    if (cop0_.interruptPending() && !in_delay_slot_) {
        commit_pending_load();
        cop0_.enter_exception(state_, CpuException::Interrupt, state_.pc, in_delay_slot_);
        in_delay_slot_ = false;
        result.status = CpuStepStatus::ExceptionTaken;
        return result;
    }

    if ((state_.pc & 3u) != 0) {
        commit_pending_load();
        cop0_.enter_exception(state_, CpuException::AddressLoad, state_.pc, in_delay_slot_, state_.pc);
        in_delay_slot_ = false;
        result.status = CpuStepStatus::ExceptionTaken;
        return result;
    }

    std::uint32_t raw = 0;
    if (!bus_.read32(state_.pc, raw)) {
        cop0_.enter_exception(state_, CpuException::InstructionBusError,
                              state_.pc, in_delay_slot_);
        in_delay_slot_ = false;
        result.status = CpuStepStatus::ExceptionTaken;
        return result;
    }
    result.instruction = raw;

    const Instruction ins(raw);
    const auto rs = state_.gpr[ins.rs()];
    // Consecutive LWL/LWR instructions targeting the same register form one
    // unaligned word load. Forward the pending partial result so the second
    // merge combines with the first instead of the pre-load register value.
    const bool merge_load = (ins.opcode() == 0x22u || ins.opcode() == 0x26u) &&
                            pending_load_valid_ &&
                            pending_load_register_ == ins.rt();
    const auto rt = merge_load ? pending_load_value_ : state_.gpr[ins.rt()];
    // Ordinary instructions still observe the R3000A load delay. The paired
    // LWL/LWR forwarding above is the special case needed for unaligned loads.
    commit_pending_load();
    const auto imm = ins.signed_immediate();
    const auto uimm = static_cast<std::uint32_t>(ins.immediate());
    const auto pc = state_.pc;
    const bool was_delay_slot = in_delay_slot_;
    auto raise_exception = [&](CpuException code, std::uint32_t bad_vaddr = 0u) {
        cop0_.enter_exception(state_, code, pc, was_delay_slot, bad_vaddr);
        result.status = CpuStepStatus::ExceptionTaken;
        in_delay_slot_ = false;
    };

    // Advance first. A taken branch replaces next_pc, leaving exactly one
    // instruction at the sequential PC to execute as the branch delay slot.
    state_.pc = state_.next_pc;
    state_.next_pc += 4u;
    in_delay_slot_ = false;

    const bool cache_isolated = (cop0_.read(Cop0::kStatus) & (1u << 16)) != 0u;
    auto load_address = [&](std::uint32_t address, std::uint32_t& value) -> bool {
        if ((address & 3u) != 0) {
            raise_exception(CpuException::AddressLoad, address);
            return false;
        }
        if (!bus_.read32(address, value)) {
            raise_exception(CpuException::DataBusError);
            return false;
        }
        return true;
    };

    switch (ins.opcode()) {
    case 0x00: { // SPECIAL
        const auto fn = ins.function();
        const auto rsField = ins.rs();
        const auto rtField = ins.rt();
        const auto rdField = ins.rd();
        const auto shamtField = ins.shift_amount();
        bool malformed = false;
        switch (fn) {
        case 0x00: case 0x02: case 0x03: // SLL/SRL/SRA
            malformed = rsField != 0u;
            break;
        case 0x04: case 0x06: case 0x07: // SLLV/SRLV/SRAV
            malformed = shamtField != 0u;
            break;
        case 0x08: // JR
            malformed = rtField != 0u || rdField != 0u || shamtField != 0u;
            break;
        case 0x09: // JALR
            malformed = rtField != 0u || shamtField != 0u;
            break;
        case 0x10: case 0x12: // MFHI/MFLO
            malformed = rsField != 0u || rtField != 0u || shamtField != 0u;
            break;
        case 0x11: case 0x13: // MTHI/MTLO
            malformed = rtField != 0u || rdField != 0u || shamtField != 0u;
            break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: // MULT/MULTU/DIV/DIVU
            malformed = rdField != 0u || shamtField != 0u;
            break;
        case 0x20: case 0x21: case 0x22: case 0x23:
        case 0x24: case 0x25: case 0x26: case 0x27:
        case 0x2A: case 0x2B: // register ALU
            malformed = shamtField != 0u;
            break;
        default:
            break; // SYSCALL/BREAK carry a code field; other unknown functions trap below.
        }
        if (malformed) {
            raise_exception(CpuException::ReservedInstruction);
            break;
        }
        switch (fn) {
        case 0x00: write_reg(ins.rd(), rt << ins.shift_amount()); break; // SLL
        case 0x02: write_reg(ins.rd(), rt >> ins.shift_amount()); break; // SRL
        case 0x03: write_reg(ins.rd(), arithmetic_shift_right(rt, ins.shift_amount())); break; // SRA
        case 0x04: write_reg(ins.rd(), rt << (rs & 31u)); break; // SLLV
        case 0x06: write_reg(ins.rd(), rt >> (rs & 31u)); break; // SRLV
        case 0x07: write_reg(ins.rd(), arithmetic_shift_right(rt, rs)); break; // SRAV
        case 0x08: branch(rs); in_delay_slot_ = true; break; // JR
        case 0x09: write_reg(ins.rd(), state_.pc + 4u);
                   branch(rs); in_delay_slot_ = true; break; // JALR
        case 0x10: write_reg(ins.rd(), state_.hi); break; // MFHI
        case 0x11: state_.hi = rs; break; // MTHI
        case 0x12: write_reg(ins.rd(), state_.lo); break; // MFLO
        case 0x13: state_.lo = rs; break; // MTLO
        case 0x18: { // MULT
            const auto product = static_cast<std::int64_t>(static_cast<std::int32_t>(rs)) *
                                 static_cast<std::int64_t>(static_cast<std::int32_t>(rt));
            const auto bits = static_cast<std::uint64_t>(product);
            state_.lo = static_cast<std::uint32_t>(bits);
            state_.hi = static_cast<std::uint32_t>(bits >> 32);
            result.cycles = 5;
            break;
        }
        case 0x19: { // MULTU
            const auto product = static_cast<std::uint64_t>(rs) * rt;
            state_.lo = static_cast<std::uint32_t>(product);
            state_.hi = static_cast<std::uint32_t>(product >> 32);
            result.cycles = 5;
            break;
        }
        case 0x1A: // DIV
            if (rt != 0) {
                const auto a = static_cast<std::int32_t>(rs);
                const auto b = static_cast<std::int32_t>(rt);
                if (a == std::numeric_limits<std::int32_t>::min() && b == -1) {
                    state_.lo = static_cast<std::uint32_t>(a);
                    state_.hi = 0;
                } else {
                    state_.lo = static_cast<std::uint32_t>(a / b);
                    state_.hi = static_cast<std::uint32_t>(a % b);
                }
            } else {
                state_.lo = (static_cast<std::int32_t>(rs) >= 0) ? 0xFFFFFFFFu : 1u;
                state_.hi = rs;
            }
            result.cycles = 36;
            break;
        case 0x1B: // DIVU
            if (rt != 0) { state_.lo = rs / rt; state_.hi = rs % rt; }
            else { state_.lo = 0xFFFFFFFFu; state_.hi = rs; }
            result.cycles = 36;
            break;
        case 0x20: { // ADD
            const auto sum = static_cast<std::int64_t>(static_cast<std::int32_t>(rs)) +
                             static_cast<std::int64_t>(static_cast<std::int32_t>(rt));
            if (sum < std::numeric_limits<std::int32_t>::min() || sum > std::numeric_limits<std::int32_t>::max())
                raise_exception(CpuException::ArithmeticOverflow);
            else write_reg(ins.rd(), static_cast<std::uint32_t>(sum));
            break;
        }
        case 0x21: write_reg(ins.rd(), rs + rt); break; // ADDU
        case 0x22: {
            const auto difference = static_cast<std::int64_t>(static_cast<std::int32_t>(rs)) -
                                    static_cast<std::int64_t>(static_cast<std::int32_t>(rt));
            if (difference < std::numeric_limits<std::int32_t>::min() || difference > std::numeric_limits<std::int32_t>::max())
                raise_exception(CpuException::ArithmeticOverflow);
            else write_reg(ins.rd(), static_cast<std::uint32_t>(difference));
            break;
        }
        case 0x23: write_reg(ins.rd(), rs - rt); break; // SUBU
        case 0x0C: raise_exception(CpuException::Syscall); break;
        case 0x0D: raise_exception(CpuException::Breakpoint); break;
        case 0x24: write_reg(ins.rd(), rs & rt); break; // AND
        case 0x25: write_reg(ins.rd(), rs | rt); break; // OR
        case 0x26: write_reg(ins.rd(), rs ^ rt); break; // XOR
        case 0x27: write_reg(ins.rd(), ~(rs | rt)); break; // NOR
        case 0x2A: write_reg(ins.rd(), static_cast<std::int32_t>(rs) <
                                      static_cast<std::int32_t>(rt)); break; // SLT
        case 0x2B: write_reg(ins.rd(), rs < rt); break; // SLTU
        default: raise_exception(CpuException::ReservedInstruction); break;
        }
        break;
    }

    case 0x01: { // REGIMM: BLTZ / BGEZ / BLTZAL / BGEZAL
        const auto condition = ins.rt();
        const bool negative = static_cast<std::int32_t>(rs) < 0;
        const bool taken = (condition & 1u) != 0u ? !negative : negative;
        // R3000A treats the REGIMM link encodings as branch-and-link regardless
        // of the branch condition. Other rt values alias BLTZ/BGEZ by bit 0.
        const bool link = condition == 0x10u || condition == 0x11u;

        if (link) write_reg(31, state_.pc + 4u);
        if (taken)
            branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
        // REGIMM branches execute one delay-slot instruction whether taken or not.
        in_delay_slot_ = true;
        break;
    }

    case 0x02: // J
        branch((state_.pc & 0xF0000000u) | (ins.jump_index() << 2));
        in_delay_slot_ = true;
        break;
    case 0x03: // JAL
        write_reg(31, state_.pc + 4u);
        branch((state_.pc & 0xF0000000u) | (ins.jump_index() << 2));
        in_delay_slot_ = true;
        break;
    case 0x04: // BEQ
        if (rs == rt) branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
        in_delay_slot_ = true;
        break;
    case 0x05: // BNE
        if (rs != rt) branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
        in_delay_slot_ = true;
        break;
    case 0x06: // BLEZ
        if (ins.rt() != 0u) raise_exception(CpuException::ReservedInstruction);
        else {
            if (static_cast<std::int32_t>(rs) <= 0) branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
            in_delay_slot_ = true;
        }
        break;
    case 0x07: // BGTZ
        if (ins.rt() != 0u) raise_exception(CpuException::ReservedInstruction);
        else {
            if (static_cast<std::int32_t>(rs) > 0) branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
            in_delay_slot_ = true;
        }
        break;
    case 0x08: {
        const auto sum = static_cast<std::int64_t>(static_cast<std::int32_t>(rs)) + imm;
        if (sum < std::numeric_limits<std::int32_t>::min() || sum > std::numeric_limits<std::int32_t>::max())
            raise_exception(CpuException::ArithmeticOverflow);
        else write_reg(ins.rt(), static_cast<std::uint32_t>(sum));
        break;
    }
    case 0x09: write_reg(ins.rt(), rs + static_cast<std::uint32_t>(imm)); break; // ADDIU
    case 0x0A: write_reg(ins.rt(), static_cast<std::int32_t>(rs) < imm); break; // SLTI
    case 0x0B: write_reg(ins.rt(), rs < static_cast<std::uint32_t>(imm)); break; // SLTIU
    case 0x0C: write_reg(ins.rt(), rs & uimm); break; // ANDI
    case 0x0D: write_reg(ins.rt(), rs | uimm); break; // ORI
    case 0x0E: write_reg(ins.rt(), rs ^ uimm); break; // XORI
    case 0x0F:
        if (ins.rs() != 0u) raise_exception(CpuException::ReservedInstruction);
        else write_reg(ins.rt(), uimm << 16);
        break;

    case 0x10: { // COP0
        switch (ins.rs()) {
        case 0x00: // MFC0
            if ((ins.raw & 0x7FFu) == 0u)
                write_reg(ins.rt(), cop0_.read(ins.rd()));
            else
                raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x04: // MTC0
            if ((ins.raw & 0x7FFu) == 0u)
                cop0_.write(ins.rd(), rt);
            else
                raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x10: // RFE has a fixed encoding: 0x42000010
            if (ins.rt() == 0u && ins.rd() == 0u &&
                ins.shift_amount() == 0u && ins.function() == 0x10u)
                cop0_.return_from_exception();
            else
                raise_exception(CpuException::ReservedInstruction);
            break;
        default:
            raise_exception(CpuException::ReservedInstruction);
            break;
        }
        break;
    }

    case 0x12: { // COP2: GTE register transfers, branches, and commands
        if ((cop0_.read(Cop0::kStatus) & (1u << 30)) == 0u) {
            raise_exception(CpuException::CoprocessorUnusable);
            break;
        }
        const auto cop2rs = ins.rs();
        switch (cop2rs) {
        case 0x00: // MFC2
            if ((ins.raw & 0x7FFu) == 0u) schedule_load(ins.rt(), gte_.readData(ins.rd()));
            else raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x02: // CFC2
            if ((ins.raw & 0x7FFu) == 0u) schedule_load(ins.rt(), gte_.readControl(ins.rd()));
            else raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x04: // MTC2
            if ((ins.raw & 0x7FFu) == 0u) gte_.writeData(ins.rd(), rt);
            else raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x06: // CTC2
            if ((ins.raw & 0x7FFu) == 0u) gte_.writeControl(ins.rd(), rt);
            else raise_exception(CpuException::ReservedInstruction);
            break;
        case 0x08: { // BC2F / BC2T
            if ((ins.rt() & 0x1Eu) != 0u) {
                raise_exception(CpuException::ReservedInstruction);
                break;
            }
            const bool condition = gte_.flagSet();
            const bool take = (ins.rt() & 1u) ? condition : !condition;
            if (take) branch(state_.pc + (static_cast<std::uint32_t>(imm) << 2));
            in_delay_slot_ = true;
            break;
        }
        default:
            if (cop2rs == 0x10u) {
                result.cycles = gte_.execute(ins.raw);
                if (result.cycles == 0u) raise_exception(CpuException::ReservedInstruction);
            } else {
                raise_exception(CpuException::ReservedInstruction);
            }
            break;
        }
        break;
    }

    case 0x22: { // LWL — little-endian left word merge
        const auto address = rs + static_cast<std::uint32_t>(imm);
        const auto aligned = address & ~3u;
        std::uint32_t memory = 0;
        if (bus_.read32(aligned, memory)) {
            const auto shift = (address & 3u) * 8u;
            const auto mask = 0x00FFFFFFu >> shift;
            schedule_load(ins.rt(), (rt & mask) | (memory << (24u - shift)));
        } else raise_exception(CpuException::DataBusError);
        break;
    }
    case 0x26: { // LWR — little-endian right word merge
        const auto address = rs + static_cast<std::uint32_t>(imm);
        const auto aligned = address & ~3u;
        std::uint32_t memory = 0;
        if (bus_.read32(aligned, memory)) {
            const auto shift = (address & 3u) * 8u;
            const auto mask = 0xFFFFFF00u << (24u - shift);
            schedule_load(ins.rt(), (rt & mask) | (memory >> shift));
        } else raise_exception(CpuException::DataBusError);
        break;
    }
    case 0x20: { // LB
        std::uint8_t v = 0;
        if (bus_.read8(rs + static_cast<std::uint32_t>(imm), v))
            schedule_load(ins.rt(), sign_extend8(v));
        else raise_exception(CpuException::DataBusError);
        break;
    }
    case 0x21: { // LH
        const auto a = rs + static_cast<std::uint32_t>(imm);
        std::uint16_t v = 0;
        if (a & 1u) raise_exception(CpuException::AddressLoad, a);
        else if (bus_.read16(a, v)) schedule_load(ins.rt(), sign_extend16(v));
        else raise_exception(CpuException::DataBusError);
        break;
    }
    case 0x23: { std::uint32_t v = 0; if (load_address(rs + static_cast<std::uint32_t>(imm), v)) schedule_load(ins.rt(), v); break; } // LW
    case 0x24: { std::uint8_t v = 0; if (bus_.read8(rs + static_cast<std::uint32_t>(imm), v)) schedule_load(ins.rt(), v); else raise_exception(CpuException::DataBusError); break; } // LBU
    case 0x25: { const auto a = rs + static_cast<std::uint32_t>(imm); std::uint16_t v = 0; if (a & 1u) raise_exception(CpuException::AddressLoad, a); else if (bus_.read16(a, v)) schedule_load(ins.rt(), v); else raise_exception(CpuException::DataBusError); break; } // LHU
    case 0x2A: { // SWL — little-endian left word merge
        if (cache_isolated) break;
        const auto address = rs + static_cast<std::uint32_t>(imm);
        const auto aligned = address & ~3u;
        std::uint32_t memory = 0;
        if (!bus_.read32(aligned, memory)) raise_exception(CpuException::DataBusError);
        else {
            const auto shift = (address & 3u) * 8u;
            const auto mask = 0xFFFFFFFFu >> (24u - shift);
            const auto merged = (memory & ~mask) | (rt >> (24u - shift));
            if (!bus_.write32(aligned, merged)) raise_exception(CpuException::DataBusError);
        }
        break;
    }
    case 0x2E: { // SWR — little-endian right word merge
        if (cache_isolated) break;
        const auto address = rs + static_cast<std::uint32_t>(imm);
        const auto aligned = address & ~3u;
        std::uint32_t memory = 0;
        if (!bus_.read32(aligned, memory)) raise_exception(CpuException::DataBusError);
        else {
            const auto shift = (address & 3u) * 8u;
            const auto mask = 0xFFFFFFFFu << shift;
            const auto merged = (memory & ~mask) | (rt << shift);
            if (!bus_.write32(aligned, merged)) raise_exception(CpuException::DataBusError);
        }
        break;
    }
    case 0x28: if (cache_isolated) break; else if (!bus_.write8(rs + static_cast<std::uint32_t>(imm), static_cast<std::uint8_t>(rt))) raise_exception(CpuException::DataBusError); break;
    case 0x29: { if (cache_isolated) break; const auto a = rs + static_cast<std::uint32_t>(imm); if (a & 1u) raise_exception(CpuException::AddressStore, a); else if (!bus_.write16(a, static_cast<std::uint16_t>(rt))) raise_exception(CpuException::DataBusError); break; }
    case 0x2B: { if (cache_isolated) break; const auto a = rs + static_cast<std::uint32_t>(imm); if (a & 3u) raise_exception(CpuException::AddressStore, a); else if (!bus_.write32(a, rt)) raise_exception(CpuException::DataBusError); break; }
    default:
        raise_exception(CpuException::ReservedInstruction);
        break;
    }

    state_.gpr[0] = 0;
    return result;
}

} // namespace nexus::ps1
