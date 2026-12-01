#include "CpuCore.hpp"
#include "Cop0.hpp"

#include <array>
#include <cassert>
#include <cstdint>

using namespace nexus::ps1;

class TestBus final : public CpuBus {
public:
    std::array<std::uint8_t, 4096> memory{};

    bool read8(std::uint32_t a, std::uint8_t& v) override {
        if (a >= memory.size()) return false;
        v = memory[a]; return true;
    }
    bool read16(std::uint32_t a, std::uint16_t& v) override {
        if (a + 1 >= memory.size()) return false;
        v = static_cast<std::uint16_t>(memory[a]) |
            (static_cast<std::uint16_t>(memory[a + 1]) << 8); return true;
    }
    bool read32(std::uint32_t a, std::uint32_t& v) override {
        if (a + 3 >= memory.size()) return false;
        v = static_cast<std::uint32_t>(memory[a]) |
            (static_cast<std::uint32_t>(memory[a + 1]) << 8) |
            (static_cast<std::uint32_t>(memory[a + 2]) << 16) |
            (static_cast<std::uint32_t>(memory[a + 3]) << 24); return true;
    }
    bool write8(std::uint32_t a, std::uint8_t v) override {
        if (a >= memory.size()) return false;
        memory[a] = v; return true;
    }
    bool write16(std::uint32_t a, std::uint16_t v) override {
        return write8(a, static_cast<std::uint8_t>(v)) &&
               write8(a + 1, static_cast<std::uint8_t>(v >> 8));
    }
    bool write32(std::uint32_t a, std::uint32_t v) override {
        return write16(a, static_cast<std::uint16_t>(v)) &&
               write16(a + 2, static_cast<std::uint16_t>(v >> 16));
    }
};

static std::uint32_t i_type(unsigned op, unsigned rs, unsigned rt, std::int16_t imm) {
    return (op << 26) | (rs << 21) | (rt << 16) |
           static_cast<std::uint16_t>(imm);
}
static void put(TestBus& bus, unsigned address, std::uint32_t word) {
    assert(bus.write32(address, word));
}
static std::uint32_t r_type(unsigned rs, unsigned rt, unsigned rd, unsigned sh, unsigned fn) {
    return (rs << 21) | (rt << 16) | (rd << 11) | (sh << 6) | fn;
}
static std::uint32_t j_type(unsigned op, unsigned target) {
    return (op << 26) | ((target >> 2) & 0x03FFFFFFu);
}

int main() {
    {
        TestBus bus;
        CpuCore cpu(bus);
        cpu.reset(0);
        put(bus, 0, i_type(0x09, 0, 1, 42)); // ADDIU r1, r0, 42
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[1] == 42);
        assert(cpu.state().gpr[0] == 0);
    }
    {
        TestBus bus;
        CpuCore cpu(bus);
        cpu.reset(0);
        cpu.state().gpr[1] = 0xFFFFFFFFu;
        put(bus, 0, i_type(0x01, 1, 0, 2)); // BLTZ r1, +2
        put(bus, 4, i_type(0x09, 0, 2, 7));  // delay slot
        put(bus, 12, i_type(0x09, 0, 3, 9)); // branch target
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().pc == 4);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 7);
        assert(cpu.state().pc == 12);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[3] == 9);
    }
    {
        TestBus bus;
        CpuCore cpu(bus);
        cpu.reset(0);
        cpu.state().gpr[1] = 1;
        put(bus, 0, i_type(0x01, 1, 1, 2)); // BGEZ r1, +2
        put(bus, 4, 0);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().pc == 4);
        assert(cpu.state().next_pc == 12);
    }
    {
        TestBus bus;
        CpuCore cpu(bus);
        cpu.reset(0);
        cpu.state().gpr[1] = 0x100;
        cpu.state().gpr[2] = 7;
        assert(bus.write32(0x100, 0x12345678u));
        put(bus, 0, i_type(0x23, 1, 2, 0)); // LW r2, 0(r1)
        put(bus, 4, i_type(0x09, 2, 3, 1)); // ADDIU r3, r2, 1 (sees old r2)
        put(bus, 8, i_type(0x09, 2, 4, 0)); // ADDIU r4, r2, 0 (sees loaded value)
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 7); // load is still pending
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[3] == 8); // delay instruction read old r2
        assert(cpu.state().gpr[2] == 0x12345678u); // load commits after operand read
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[4] == 0x12345678u);
    }
    {
        TestBus bus;
        CpuCore cpu(bus);
        cpu.reset(0);
        cpu.state().gpr[1] = 0x100;
        assert(bus.write32(0x100, 0xAABBCCDDu));
        put(bus, 0, i_type(0x23, 1, 2, 0)); // LW r2, 0(r1)
        put(bus, 4, i_type(0x09, 0, 2, 9)); // ADDIU r2, r0, 9
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 9); // following instruction's write wins
    }

    // Register ALU and shift instruction coverage.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x80000001u; cpu.state().gpr[2]=3;
        put(bus,0,r_type(0,1,3,1,0x00)); put(bus,4,r_type(0,1,4,1,0x02));
        put(bus,8,r_type(0,1,5,1,0x03)); put(bus,12,r_type(2,1,6,0,0x04));
        put(bus,16,r_type(2,1,7,0,0x06)); put(bus,20,r_type(2,1,8,0,0x07));
        put(bus,24,r_type(1,2,9,0,0x24)); put(bus,28,r_type(1,2,10,0,0x25));
        put(bus,32,r_type(1,2,11,0,0x26)); put(bus,36,r_type(1,2,12,0,0x27));
        put(bus,40,r_type(1,2,13,0,0x2A)); put(bus,44,r_type(1,2,14,0,0x2B));
        for(int i=0;i<12;i++) assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==2 && cpu.state().gpr[4]==0x40000000u);
        assert(cpu.state().gpr[5]==0xC0000000u && cpu.state().gpr[6]==8u);
        assert(cpu.state().gpr[7]==0x10000000u && cpu.state().gpr[8]==0xF0000000u);
        assert(cpu.state().gpr[9]==1 && cpu.state().gpr[10]==0x80000003u);
        assert(cpu.state().gpr[11]==0x80000002u && cpu.state().gpr[12]==0x7FFFFFFCu);
        assert(cpu.state().gpr[13]==1 && cpu.state().gpr[14]==0);
    }
    // Immediate arithmetic/logical instructions.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0); cpu.state().gpr[1]=10;
        put(bus,0,i_type(0x09,1,2,-3)); put(bus,4,i_type(0x0A,1,3,11));
        put(bus,8,i_type(0x0B,1,4,-1)); put(bus,12,i_type(0x0C,1,5,7));
        put(bus,16,i_type(0x0D,1,6,5)); put(bus,20,i_type(0x0E,1,7,3));
        put(bus,24,i_type(0x0F,0,8,0x1234));
        for(int i=0;i<7;i++) assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==7 && cpu.state().gpr[3]==1 && cpu.state().gpr[4]==1);
        assert(cpu.state().gpr[5]==2 && cpu.state().gpr[6]==15 && cpu.state().gpr[7]==9);
        assert(cpu.state().gpr[8]==0x12340000u);
    }
    // Byte, halfword and word load/store opcodes.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x100; cpu.state().gpr[2]=0x12345678u;
        assert(bus.write32(0x100,0x80FF7F01u));
        put(bus,0,i_type(0x20,1,3,0)); put(bus,4,0); // LB + load delay slot
        put(bus,8,i_type(0x21,1,4,2)); put(bus,12,0); // LH
        put(bus,16,i_type(0x23,1,5,0)); put(bus,20,0); // LW
        put(bus,24,i_type(0x24,1,6,1)); put(bus,28,0); // LBU
        put(bus,32,i_type(0x25,1,7,0)); put(bus,36,0); // LHU
        put(bus,40,i_type(0x28,1,2,4)); // SB
        put(bus,44,i_type(0x29,1,2,6)); // SH
        put(bus,48,i_type(0x2B,1,2,8)); // SW
        for(int i=0;i<13;i++) assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==1u);
        assert(cpu.state().gpr[4]==0xFFFF80FFu);
        assert(cpu.state().gpr[5]==0x80FF7F01u);
        assert(cpu.state().gpr[6]==0x7Fu && cpu.state().gpr[7]==0x7F01u);
        std::uint32_t stored=0; assert(bus.read32(0x108,stored)); assert(stored==0x12345678u);
    }
    // JAL target, link address, and delay-slot execution.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus,0,j_type(0x03,16)); put(bus,4,i_type(0x09,0,1,5));
        put(bus,16,i_type(0x09,0,2,6));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[31]==8 && cpu.state().pc==4 && cpu.state().next_pc==16);
        assert(cpu.step().status==CpuStepStatus::Executed && cpu.state().gpr[1]==5);
        assert(cpu.step().status==CpuStepStatus::Executed && cpu.state().gpr[2]==6);
    }
    // HI/LO multiply/divide and transfer operations.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=6; cpu.state().gpr[2]=7;
        put(bus,0,r_type(1,2,0,0,0x18)); put(bus,4,r_type(0,0,3,0,0x12));
        put(bus,8,r_type(0,0,4,0,0x10)); put(bus,12,r_type(1,2,0,0,0x1A));
        put(bus,16,r_type(1,2,0,0,0x1B)); put(bus,20,r_type(1,0,0,0,0x11));
        put(bus,24,r_type(2,0,0,0,0x13)); put(bus,28,r_type(0,0,5,0,0x10));
        put(bus,32,r_type(0,0,6,0,0x12));
        for(int i=0;i<9;i++) assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==42 && cpu.state().gpr[4]==0);
        assert(cpu.state().gpr[5]==6 && cpu.state().gpr[6]==7);
    }

    // Not-taken conditional branches still execute exactly one delay-slot instruction.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 1;
        put(bus,0,i_type(0x04,1,0,3)); // BEQ r1, r0, +3 (not taken)
        put(bus,4,i_type(0x09,0,2,11)); // delay slot
        put(bus,8,i_type(0x09,0,3,13)); // sequential instruction
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().pc==4 && cpu.state().next_pc==8);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==11 && cpu.state().pc==8);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==13);
    }
    // Signed divide corner cases: overflow and division by zero.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x80000000u; cpu.state().gpr[2]=0xFFFFFFFFu;
        put(bus,0,r_type(1,2,0,0,0x1A)); // INT_MIN / -1
        put(bus,4,r_type(1,0,0,0,0x1A)); // INT_MIN / 0
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().lo==0x80000000u && cpu.state().hi==0u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().lo==1u && cpu.state().hi==0x80000000u);
    }
    // Unsigned divide by zero follows the R3000A HI/LO result convention.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=123u; cpu.state().gpr[2]=0u;
        put(bus,0,r_type(1,2,0,0,0x1B));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().lo==0xFFFFFFFFu && cpu.state().hi==123u);
    }


    // CP0 exception entry: EPC, Cause.ExcCode, BD, and normal exception vector.
    {
        Cop0 cp0;
        CpuState cpu;
        cp0.reset();
        cpu.reset(0);
        cp0.write(Cop0::kStatus, 0x00000015u);
        cp0.enter_exception(cpu, CpuException::Syscall, 0x00001000u, false);
        assert(cpu.pc == 0x80000080u && cpu.next_pc == 0x80000084u);
        assert(cp0.read(Cop0::kEpc) == 0x00001000u);
        assert(((cp0.read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::Syscall));
        assert((cp0.read(Cop0::kCause) & Cop0::kCauseBranchDelay) == 0);
        assert((cp0.read(Cop0::kStatus) & 0x3Fu) == 0x00000014u);
    }
    // CP0 delay-slot exception records the branch PC and sets Cause.BD.
    {
        Cop0 cp0;
        CpuState cpu;
        cp0.reset();
        cpu.reset(0);
        cp0.enter_exception(cpu, CpuException::Breakpoint, 0x00002004u, true);
        assert(cp0.read(Cop0::kEpc) == 0x00002000u);
        assert((cp0.read(Cop0::kCause) & Cop0::kCauseBranchDelay) != 0);
        assert(((cp0.read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::Breakpoint));
    }
    // BEV selects the bootstrap exception vector; address faults update BadVaddr.
    {
        Cop0 cp0;
        CpuState cpu;
        cp0.reset();
        cpu.reset(0);
        cp0.write(Cop0::kStatus, Cop0::kStatusBev);
        cp0.enter_exception(cpu, CpuException::AddressStore, 0x00003000u,
                            false, 0x00001234u);
        assert(cpu.pc == 0xBFC00180u && cpu.next_pc == 0xBFC00184u);
        assert(cp0.read(Cop0::kBadVaddr) == 0x00001234u);
    }
    // CP0 write masks and RFE restore the previous KU/IE mode stack.
    {
        Cop0 cp0;
        cp0.reset();
        cp0.write(Cop0::kCause, 0xFFFFFFFFu);
        assert(cp0.read(Cop0::kCause) == 0x00000300u);
        cp0.write(Cop0::kBadVaddr, 0x12345678u);
        assert(cp0.read(Cop0::kBadVaddr) == 0u);
        cp0.write(Cop0::kStatus, 0x00000015u);
        CpuState cpu;
        cpu.reset(0);
        cp0.enter_exception(cpu, CpuException::Syscall, 0x400u, false);
        cp0.return_from_exception();
        assert((cp0.read(Cop0::kStatus) & 0x3Fu) == 0x00000015u);
    }

    // CPU-level COP0 transfers and RFE decode use their architectural encodings.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 0x12345678u);
        const std::uint32_t mfc0_status =
            (0x10u << 26) | (0x00u << 21) | (5u << 16) | (Cop0::kStatus << 11);
        put(bus, 0, mfc0_status);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[5] == 0x12345678u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[6] = 0x00000015u;
        const std::uint32_t mtc0_status =
            (0x10u << 26) | (0x04u << 21) | (6u << 16) | (Cop0::kStatus << 11);
        put(bus, 0, mtc0_status);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.cop0().read(Cop0::kStatus) == 0x15u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 0x2Bu);
        put(bus, 0, 0x42000010u); // RFE
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.cop0().read(Cop0::kStatus) == 0x2Au);
    }
    // Nonzero reserved fields in MFC0/MTC0/RFE encodings are RI exceptions.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, 0x40000001u); // MFC0 with a reserved low bit set
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::ReservedInstruction));
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, 0x42010010u); // RFE with nonzero reserved rt field
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::ReservedInstruction));
    }

    // A syscall in a branch delay slot must report the branch PC and set Cause.BD.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus,0,i_type(0x04,0,0,2)); // BEQ r0, r0, +2
        put(bus,4,0x0000000Cu);       // SYSCALL in delay slot
        assert(cpu.step().status==CpuStepStatus::Executed);
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(cpu.cop0().read(Cop0::kEpc)==0u);
        assert((cpu.cop0().read(Cop0::kCause)&Cop0::kCauseBranchDelay)!=0);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::Syscall));
    }
    // Misaligned halfword/word accesses raise address exceptions and update BadVaddr.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x101u;
        put(bus,0,i_type(0x21,1,2,0)); // LH from odd address
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::AddressLoad));
        assert(cpu.cop0().read(Cop0::kBadVaddr)==0x101u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x102u; cpu.state().gpr[2]=0xAABBCCDDu;
        put(bus,0,i_type(0x2B,1,2,0)); // SW to non-word-aligned address
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::AddressStore));
        assert(cpu.cop0().read(Cop0::kBadVaddr)==0x102u);
    }

    // Untaken REGIMM, BLEZ and BGTZ branches still execute their delay slots.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=1u;
        put(bus,0,i_type(0x01,1,0,2)); // BLTZ r1, not taken
        put(bus,4,i_type(0x09,0,2,21));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().next_pc==8u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==21u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=1u;
        put(bus,0,i_type(0x06,1,0,2)); // BLEZ r1, not taken
        put(bus,4,i_type(0x09,0,2,22));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().next_pc==8u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==22u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0u;
        put(bus,0,i_type(0x07,1,0,2)); // BGTZ r1, not taken
        put(bus,4,i_type(0x09,0,2,23));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().next_pc==8u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==23u);
    }
    // JR and JALR execute one delay-slot instruction; JALR writes PC+8 to rd.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=16u;
        put(bus,0,r_type(1,0,0,0,0x08)); // JR r1
        put(bus,4,i_type(0x09,0,2,31));
        put(bus,16,i_type(0x09,0,3,32));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().pc==4u && cpu.state().next_pc==16u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==31u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==32u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=20u;
        put(bus,0,r_type(1,0,5,0,0x09)); // JALR r5, r1
        put(bus,4,i_type(0x09,0,2,41));
        put(bus,20,i_type(0x09,0,3,42));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[5]==8u);
        assert(cpu.state().pc==4u && cpu.state().next_pc==20u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==41u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==42u);
    }

    // Signed ADD, SUB and ADDI overflow must trap without modifying the destination.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x7FFFFFFFu;
        cpu.state().gpr[2]=1u;
        cpu.state().gpr[3]=0x13579BDFu;
        put(bus,0,r_type(1,2,3,0,0x20)); // ADD r3, r1, r2
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(cpu.state().gpr[3]==0x13579BDFu);
        assert(cpu.cop0().read(Cop0::kEpc)==0u);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::ArithmeticOverflow));
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x80000000u;
        cpu.state().gpr[2]=1u;
        cpu.state().gpr[3]=0x2468ACE0u;
        put(bus,0,r_type(1,2,3,0,0x22)); // SUB r3, r1, r2
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(cpu.state().gpr[3]==0x2468ACE0u);
        assert(cpu.cop0().read(Cop0::kEpc)==0u);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::ArithmeticOverflow));
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x7FFFFFFFu;
        cpu.state().gpr[2]=0x55AA55AAu;
        put(bus,0,i_type(0x08,1,2,1)); // ADDI r2, r1, 1
        const auto result=cpu.step();
        assert(result.status==CpuStepStatus::ExceptionTaken);
        assert(cpu.state().gpr[2]==0x55AA55AAu);
        assert(cpu.cop0().read(Cop0::kEpc)==0u);
        assert(((cpu.cop0().read(Cop0::kCause)>>2)&0x1Fu)==
               static_cast<std::uint32_t>(CpuException::ArithmeticOverflow));
    }
    // Unsigned arithmetic wraps instead of raising signed-overflow exceptions.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0xFFFFFFFFu; cpu.state().gpr[2]=1u;
        put(bus,0,r_type(1,2,3,0,0x21)); // ADDU
        put(bus,4,r_type(2,1,4,0,0x23)); // SUBU
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==0u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[4]==2u);
    }

    // LWL merges the addressed left portion for every byte offset.
    {
        const std::uint32_t memoryWord=0x11223344u;
        const std::uint32_t initial=0xAABBCCDDu;
        const std::uint32_t expected[4]={
            0x44BBCCDDu, 0x3344CCDDu, 0x223344DDu, 0x11223344u
        };
        for(unsigned offset=0;offset<4;++offset) {
            TestBus bus; CpuCore cpu(bus); cpu.reset(0);
            cpu.state().gpr[1]=0x100u+offset; cpu.state().gpr[2]=initial;
            assert(bus.write32(0x100u,memoryWord));
            put(bus,0,i_type(0x22,1,2,0)); // LWL r2, 0(r1)
            put(bus,4,0); // load delay
            assert(cpu.step().status==CpuStepStatus::Executed);
            assert(cpu.step().status==CpuStepStatus::Executed);
            assert(cpu.state().gpr[2]==expected[offset]);
        }
    }
    // LWR merges the addressed right portion for every byte offset.
    {
        const std::uint32_t memoryWord=0x11223344u;
        const std::uint32_t initial=0xAABBCCDDu;
        const std::uint32_t expected[4]={
            0x11223344u, 0xAA112233u, 0xAABB1122u, 0xAABBCC11u
        };
        for(unsigned offset=0;offset<4;++offset) {
            TestBus bus; CpuCore cpu(bus); cpu.reset(0);
            cpu.state().gpr[1]=0x100u+offset; cpu.state().gpr[2]=initial;
            assert(bus.write32(0x100u,memoryWord));
            put(bus,0,i_type(0x26,1,2,0)); // LWR r2, 0(r1)
            put(bus,4,0); // load delay
            assert(cpu.step().status==CpuStepStatus::Executed);
            assert(cpu.step().status==CpuStepStatus::Executed);
            assert(cpu.state().gpr[2]==expected[offset]);
        }
    }
    // The conventional LWL/LWR pair must merge into one unaligned 32-bit word.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x101u; // unaligned word starts at byte 1
        assert(bus.write32(0x100u,0x44332211u));
        assert(bus.write32(0x104u,0x88776655u));
        put(bus,0,i_type(0x22,1,2,3)); // LWL r2, 3(r1): byte 0x55 -> high byte
        put(bus,4,i_type(0x26,1,2,0)); // LWR r2, 0(r1): low 3 bytes
        put(bus,8,0);                  // normal load delay after pair
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==0x55443322u);
    }

    // BLTZAL links only when its signed condition is true and always runs a delay slot.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0xFFFFFFFFu;
        cpu.state().gpr[31]=0xDEADBEEFu;
        put(bus,0,i_type(0x01,1,0x10,3)); // BLTZAL r1, +3
        put(bus,4,i_type(0x09,0,2,51));   // delay slot
        put(bus,16,i_type(0x09,0,3,52));  // branch target
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[31]==8u);
        assert(cpu.state().pc==4u && cpu.state().next_pc==16u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==51u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==52u);
    }
    // A not-taken BLTZAL still writes the link register and has a delay slot.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=1u;
        cpu.state().gpr[31]=0xCAFEBABEu;
        put(bus,0,i_type(0x01,1,0x10,3)); // BLTZAL r1, not taken
        put(bus,4,i_type(0x09,0,2,53));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[31]==8u);
        assert(cpu.state().pc==4u && cpu.state().next_pc==8u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==53u);
    }
    // BGEZAL taken and not-taken cases preserve the same link/delay-slot rules.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0u;
        put(bus,0,i_type(0x01,1,0x11,2)); // BGEZAL r1, +2
        put(bus,4,i_type(0x09,0,2,54));
        put(bus,12,i_type(0x09,0,3,55));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[31]==8u && cpu.state().next_pc==12u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==54u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[3]==55u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x80000000u;
        cpu.state().gpr[31]=0x12345678u;
        put(bus,0,i_type(0x01,1,0x11,2)); // BGEZAL r1, not taken
        put(bus,4,i_type(0x09,0,2,56));
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[31]==8u && cpu.state().next_pc==8u);
        assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==56u);
    }

    // Arithmetic right shifts are defined for all shift amounts, including 0 and 31.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1]=0x80000001u; cpu.state().gpr[5]=31u; cpu.state().gpr[7]=0u;
        put(bus,0,r_type(0,1,2,0,0x03));  // SRA r2, r1, 0
        put(bus,4,r_type(0,1,3,31,0x03)); // SRA r3, r1, 31
        put(bus,8,r_type(5,1,4,0,0x07));  // SRAV r4, r1, r5
        put(bus,12,r_type(7,1,6,0,0x07)); // SRAV r6, r1, r7
        for(int i=0;i<4;i++) assert(cpu.step().status==CpuStepStatus::Executed);
        assert(cpu.state().gpr[2]==0x80000001u);
        assert(cpu.state().gpr[3]==0xFFFFFFFFu);
        assert(cpu.state().gpr[4]==0xFFFFFFFFu);
        assert(cpu.state().gpr[6]==0x80000001u);
    }


    // R3000A BLTZAL/BGEZAL write $ra even when their condition is false.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 1u; // BLTZAL not taken
        cpu.state().gpr[31] = 0xCAFEBABEu;
        put(bus, 0, i_type(0x01, 1, 0x10, 3));
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[31] == 8u);
        assert(cpu.state().next_pc == 8u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 0x80000000u; // BGEZAL not taken
        cpu.state().gpr[31] = 0xCAFEBABEu;
        put(bus, 0, i_type(0x01, 1, 0x11, 3));
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[31] == 8u);
        assert(cpu.state().next_pc == 8u);
    }

    // Unassigned REGIMM rt values alias BLTZ/BGEZ according to rt bit zero.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 0xFFFFFFFFu;
        put(bus, 0, i_type(0x01, 1, 2, 2)); // even rt -> BLTZ
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().next_pc == 12u);
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 0u;
        put(bus, 0, i_type(0x01, 1, 3, 2)); // odd rt -> BGEZ
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().next_pc == 12u);
    }

    // Status.IsC isolates data-cache stores: no store may leak into main RAM.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 0x100u;
        cpu.state().gpr[2] = 0xA1B2C3D4u;
        assert(bus.write32(0x100u, 0x11223344u));
        cpu.cop0().write(Cop0::kStatus, 1u << 16);
        put(bus, 0, i_type(0x2B, 1, 2, 0)); // SW
        put(bus, 4, i_type(0x28, 1, 2, 1)); // SB
        put(bus, 8, i_type(0x29, 1, 2, 2)); // SH
        put(bus, 12, i_type(0x2A, 1, 2, 0)); // SWL
        put(bus, 16, i_type(0x2E, 1, 2, 0)); // SWR
        for (int i = 0; i < 5; ++i)
            assert(cpu.step().status == CpuStepStatus::Executed);
        std::uint32_t unchanged = 0;
        assert(bus.read32(0x100u, unchanged));
        assert(unchanged == 0x11223344u);
    }

    // Failed instruction fetches enter the R3000A IBE exception vector.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0x2000u);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::ExceptionTaken);
        assert(cpu.state().pc == 0xBFC00180u);
        assert(cpu.cop0().read(Cop0::kEpc) == 0x2000u);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::InstructionBusError));
    }
    // Failed data reads and writes enter the R3000A DBE exception vector.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.state().gpr[1] = 0x2000u;
        put(bus, 0, i_type(0x23, 1, 2, 0)); // LW from unmapped address
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::ExceptionTaken);
        assert(cpu.state().pc == 0xBFC00180u);
        assert(cpu.cop0().read(Cop0::kEpc) == 0u);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::DataBusError));
    }
    // Reserved field encodings must trap instead of executing as valid instructions.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, r_type(1, 0, 2, 0, 0x00)); // SLL with nonzero rs
        assert(cpu.step().status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::ReservedInstruction));
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, i_type(0x06, 1, 1, 2)); // BLEZ with nonzero rt
        assert(cpu.step().status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::ReservedInstruction));
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, i_type(0x0F, 1, 2, 0x1234)); // LUI with nonzero rs
        assert(cpu.step().status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::ReservedInstruction));
    }
    // An interrupt becoming pending after a branch is deferred until its delay slot retires.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u | (1u << 10));
        put(bus, 0, i_type(0x04, 0, 0, 2)); // BEQ r0, r0, +2
        put(bus, 4, i_type(0x09, 0, 2, 0x66)); // delay slot
        assert(cpu.step().status == CpuStepStatus::Executed);
        cpu.cop0().setHardwareInterruptPending(true);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 0x66u);
        assert(cpu.step().status == CpuStepStatus::ExceptionTaken);
        assert(cpu.cop0().read(Cop0::kEpc) == 12u);
        assert((cpu.cop0().read(Cop0::kCause) & Cop0::kCauseBranchDelay) == 0u);
    }

    // COP2 is unavailable until Status.CU2 is enabled.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        put(bus, 0, (0x12u << 26) | (0x10u << 21) | 0x28u);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::ExceptionTaken);
        assert(((cpu.cop0().read(Cop0::kCause) >> 2) & 0x1Fu) ==
               static_cast<std::uint32_t>(CpuException::CoprocessorUnusable));
    }
    // MTC2/MFC2 transfer the GTE data registers and preserve the CPU load delay.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.state().gpr[1] = 0x12345678u;
        const auto mtc2 = (0x12u << 26) | (0x04u << 21) | (1u << 16) | (9u << 11);
        const auto mfc2 = (0x12u << 26) | (0x00u << 21) | (2u << 16) | (9u << 11);
        put(bus, 0, mtc2); put(bus, 4, mfc2); put(bus, 8, 0u);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.gte().readData(9) == 0x00005678u);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 0u);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(cpu.state().gpr[2] == 0x00005678u);
    }
    // SQR runs through the COP2 command decoder and writes MAC1-3 / IR1-3.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeData(9, 3u);
        cpu.gte().writeData(10, static_cast<std::uint32_t>(-4));
        cpu.gte().writeData(11, 5u);
        const auto sqr = (0x12u << 26) | (0x10u << 21) | 0x28u;
        put(bus, 0, sqr);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::Executed);
        assert(result.cycles == 5u);
        assert(static_cast<std::int16_t>(cpu.gte().readData(9)) == 9);
        assert(static_cast<std::int16_t>(cpu.gte().readData(10)) == 16);
        assert(static_cast<std::int16_t>(cpu.gte().readData(11)) == 25);
        assert(cpu.gte().readData(25) == 9u);
    }
    // MVMVA multiplies V0 by the programmed fixed-point rotation matrix.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeControl(0, 4096u); // R11=1.0, R12=0
        cpu.gte().writeControl(1, 0u);    // R13=0, R21=0
        cpu.gte().writeControl(2, 4096u);// R22=1.0, R23=0
        cpu.gte().writeControl(3, 0u);    // R31=0, R32=0
        cpu.gte().writeControl(4, 4096u);// R33=1.0
        cpu.gte().writeData(0, 0x00020001u); // V0=(1,2,3)
        cpu.gte().writeData(1, 3u);
        const auto mvmva = (0x12u << 26) | (0x10u << 21) | (1u << 19) | (3u << 13) | 0x12u;
        put(bus, 0, mvmva);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert(static_cast<std::int16_t>(cpu.gte().readData(9)) == 1);
        assert(static_cast<std::int16_t>(cpu.gte().readData(10)) == 2);
        assert(static_cast<std::int16_t>(cpu.gte().readData(11)) == 3);
    }
    // MAC overflow is checked on the unshifted 44-bit accumulator, even with SF=12.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeControl(0, 4096u); // identity rotation
        cpu.gte().writeControl(1, 0u);
        cpu.gte().writeControl(2, 4096u);
        cpu.gte().writeControl(3, 0u);
        cpu.gte().writeControl(4, 4096u);
        cpu.gte().writeControl(5, 0x7FFFFFFFu); // TRX
        cpu.gte().writeData(0, 1u); // V0.x = 1
        const auto mvmvaSf = (0x12u << 26) | (0x10u << 21) |
                             (1u << 19) | 0x12u;
        put(bus, 0, mvmvaSf);
        assert(cpu.step().status == CpuStepStatus::Executed);
        const auto flags = cpu.gte().readControl(31);
        assert((flags & (1u << 30)) != 0u); // positive MAC1 overflow
        assert((flags & (1u << 31)) != 0u); // summary flag
    }
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeControl(0, 4096u); // identity rotation
        cpu.gte().writeControl(1, 0u);
        cpu.gte().writeControl(2, 4096u);
        cpu.gte().writeControl(3, 0u);
        cpu.gte().writeControl(4, 4096u);
        cpu.gte().writeControl(5, 0x80000000u); // TRX = INT32_MIN
        cpu.gte().writeData(0, 0x0000FFFFu); // V0.x = -1
        const auto mvmvaSf = (0x12u << 26) | (0x10u << 21) |
                             (1u << 19) | 0x12u;
        put(bus, 0, mvmvaSf);
        assert(cpu.step().status == CpuStepStatus::Executed);
        const auto flags = cpu.gte().readControl(31);
        assert((flags & (1u << 27)) != 0u); // negative MAC1 overflow
        assert((flags & (1u << 31)) != 0u); // summary flag
    }
    // DPCS interpolates the input RGB color toward the programmed far color.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeData(8, 2048u);       // IR0 = 0.5 in 12-bit fraction
        cpu.gte().writeData(6, 0x00003264u); // RGBC: R=100, G=50, B=0
        cpu.gte().writeControl(21, 3200u);
        cpu.gte().writeControl(22, 1600u);
        cpu.gte().writeControl(23, 0u);
        const auto dpcs = (0x12u << 26) | (0x10u << 21) | (1u << 19) | 0x10u;
        put(bus, 0, dpcs);
        assert(cpu.step().status == CpuStepStatus::Executed);
        const auto rgb = cpu.gte().readData(22);
        assert((rgb & 0xFFu) == 150u);
        assert(((rgb >> 8u) & 0xFFu) == 75u);
        assert(((rgb >> 16u) & 0xFFu) == 0u);
    }
    // NCS applies identity light/color matrices and modulates the source RGB.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeControl(8, 4096u);
        cpu.gte().writeControl(9, 0u);
        cpu.gte().writeControl(10, 4096u);
        cpu.gte().writeControl(11, 0u);
        cpu.gte().writeControl(12, 4096u);
        cpu.gte().writeControl(13, 0u);
        cpu.gte().writeControl(14, 0u);
        cpu.gte().writeControl(15, 0u);
        cpu.gte().writeControl(16, 4096u);
        cpu.gte().writeControl(17, 0u);
        cpu.gte().writeControl(18, 4096u);
        cpu.gte().writeControl(19, 0u);
        cpu.gte().writeControl(20, 4096u);
        cpu.gte().writeData(0, 0x10001000u); // normal=(4096,4096,4096)
        cpu.gte().writeData(1, 4096u);
        cpu.gte().writeData(6, 0x003C5064u); // RGB=(100,80,60)
        const auto ncs = (0x12u << 26) | (0x10u << 21) | (1u << 19) | 0x1Eu;
        put(bus, 0, ncs);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::Executed);
        assert(result.cycles == 14u);
        const auto rgb = cpu.gte().readData(22);
        assert((rgb & 0xFFu) == 100u);
        assert(((rgb >> 8u) & 0xFFu) == 80u);
        assert(((rgb >> 16u) & 0xFFu) == 60u);
    }
    // NCT processes all three normal vectors and advances the RGB FIFO three times.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        for (const unsigned base : {8u,16u}) {
            cpu.gte().writeControl(base+0u, 4096u);
            cpu.gte().writeControl(base+1u, 0u);
            cpu.gte().writeControl(base+2u, 4096u);
            cpu.gte().writeControl(base+3u, 0u);
            cpu.gte().writeControl(base+4u, 4096u);
        }
        cpu.gte().writeData(0, 0x10001000u);
        cpu.gte().writeData(1, 4096u);
        cpu.gte().writeData(2, 0x10001000u);
        cpu.gte().writeData(3, 4096u);
        cpu.gte().writeData(4, 0x10001000u);
        cpu.gte().writeData(5, 4096u);
        cpu.gte().writeData(6, 0x003C5064u);
        const auto nct = (0x12u << 26) | (0x10u << 21) | (1u << 19) | 0x20u;
        put(bus, 0, nct);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::Executed);
        assert(result.cycles == 30u);
        for (unsigned index=20u; index<=22u; ++index) {
            const auto rgb=cpu.gte().readData(index);
            assert((rgb & 0xFFu) == 100u);
            assert(((rgb >> 8u) & 0xFFu) == 80u);
            assert(((rgb >> 16u) & 0xFFu) == 60u);
        }
    }
    // DPCT depth-cues all three RGB FIFO entries in order.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeData(8, 2048u); // IR0 = 0.5
        cpu.gte().writeData(20, 0x00000064u); // RGB0 R=100
        cpu.gte().writeData(21, 0x00000032u); // RGB1 R=50
        cpu.gte().writeData(22, 0x00000019u); // RGB2 R=25
        cpu.gte().writeControl(21, 3200u); // far red = 200
        const auto dpct = (0x12u << 26) | (0x10u << 21) | (1u << 19) | 0x2Au;
        put(bus, 0, dpct);
        const auto result = cpu.step();
        assert(result.status == CpuStepStatus::Executed);
        assert(result.cycles == 17u);
        assert((cpu.gte().readData(20) & 0xFFu) == 150u);
        assert((cpu.gte().readData(21) & 0xFFu) == 125u);
        assert((cpu.gte().readData(22) & 0xFFu) == 112u);
    }
    // RTPS applies the identity rotation, perspective projection, and depth FIFO.
    {
        TestBus bus; CpuCore cpu(bus); cpu.reset(0);
        cpu.cop0().write(Cop0::kStatus, 1u << 30);
        cpu.gte().writeControl(0, 4096u);
        cpu.gte().writeControl(1, 0u);
        cpu.gte().writeControl(2, 4096u);
        cpu.gte().writeControl(3, 0u);
        cpu.gte().writeControl(4, 4096u);
        cpu.gte().writeControl(24, 320u << 16);
        cpu.gte().writeControl(25, 240u << 16);
        cpu.gte().writeControl(26, 100u);
        cpu.gte().writeData(0, 0x0014000Au); // V0=(10,20,100)
        cpu.gte().writeData(1, 100u);
        const auto rtps = (0x12u << 26) | (0x10u << 21) | (1u << 19) | 0x01u;
        put(bus, 0, rtps);
        assert(cpu.step().status == CpuStepStatus::Executed);
        assert((cpu.gte().readData(14) & 0xFFFFu) == 330u); // SXY2.X
        assert((cpu.gte().readData(14) >> 16u) == 260u); // SXY2.Y
        assert(cpu.gte().readData(19) == 100u);        // SZ3
    }
    // The GTE screen-coordinate FIFO and leading-sign counter have special register behavior.
    {
        Gte gte;
        gte.writeData(12, 0x00020001u);
        gte.writeData(13, 0x00040003u);
        gte.writeData(14, 0x00060005u);
        assert(gte.readData(15) == 0x00060005u);
        gte.writeData(30, 0x0000000Fu);
        assert(gte.readData(31) == 28u);
    }


    // NCDS performs normal-color modulation followed by depth cueing in one RGB FIFO push.
    {
        Gte gte;
        gte.writeControl(8,4096u); gte.writeControl(9,0u);
        gte.writeControl(10,4096u); gte.writeControl(11,0u);
        gte.writeControl(12,4096u); gte.writeControl(13,0u);
        gte.writeControl(16,4096u); gte.writeControl(17,0u);
        gte.writeControl(18,4096u); gte.writeControl(19,0u);
        gte.writeControl(20,4096u);
        gte.writeControl(21,3200u); gte.writeControl(22,2560u); gte.writeControl(23,1920u);
        gte.writeData(0,0x10001000u); gte.writeData(1,4096u);
        gte.writeData(6,0x003C5064u); gte.writeData(8,2048u);
        gte.writeData(20,0x00000011u); gte.writeData(21,0x00000022u);
        const auto cycles=gte.execute((1u<<19u)|0x13u);
        assert(cycles==17u);
        assert((gte.readData(20)&0xFFu)==0x22u); // exactly one FIFO advance
        assert((gte.readData(21)&0xFFu)==0x11u);
        assert((gte.readData(22)&0xFFu)==150u);
        assert(((gte.readData(22)>>8u)&0xFFu)==120u);
        assert(((gte.readData(22)>>16u)&0xFFu)==90u);
    }
    // CDP applies color-matrix modulation to the current IR vector, then depth-cues it.
    {
        Gte gte;
        gte.writeControl(16,4096u); gte.writeControl(17,0u);
        gte.writeControl(18,4096u); gte.writeControl(19,0u);
        gte.writeControl(20,4096u);
        gte.writeControl(21,3200u); gte.writeControl(22,2560u); gte.writeControl(23,1920u);
        gte.writeData(6,0x003C5064u);
        gte.writeData(8,2048u); gte.writeData(9,4096u);
        gte.writeData(10,4096u); gte.writeData(11,4096u);
        assert(gte.execute((1u<<19u)|0x14u)==13u);
        assert((gte.readData(22)&0xFFu)==150u);
        assert(((gte.readData(22)>>8u)&0xFFu)==120u);
        assert(((gte.readData(22)>>16u)&0xFFu)==90u);
    }
    // NCDT runs the NCDS pipeline for all three normal vectors.
    {
        Gte gte;
        for (const unsigned base : {8u,16u}) {
            gte.writeControl(base+0u,4096u); gte.writeControl(base+1u,0u);
            gte.writeControl(base+2u,4096u); gte.writeControl(base+3u,0u);
            gte.writeControl(base+4u,4096u);
        }
        gte.writeControl(20,4096u);
        gte.writeControl(21,3200u); gte.writeControl(22,2560u); gte.writeControl(23,1920u);
        for (unsigned v=0;v<3u;++v) {
            gte.writeData(v*2u,0x10001000u); gte.writeData(v*2u+1u,4096u);
        }
        gte.writeData(6,0x003C5064u); gte.writeData(8,2048u);
        assert(gte.execute((1u<<19u)|0x16u)==44u);
        for (unsigned i=20u;i<=22u;++i) {
            assert((gte.readData(i)&0xFFu)==150u);
            assert(((gte.readData(i)>>8u)&0xFFu)==120u);
            assert(((gte.readData(i)>>16u)&0xFFu)==90u);
        }
    }
    return 0;
}
