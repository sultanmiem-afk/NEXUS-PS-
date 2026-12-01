#pragma once

#include <array>
#include <cstdint>
#include <algorithm>

namespace nexus::ps1 {

// Integer GTE register file and first command subset. Arithmetic uses widened
// intermediates; this is an instruction-level model, not a cycle-accurate GTE.
class Gte {
public:
    void reset() noexcept { data_.fill(0); control_.fill(0); }

    std::uint32_t readData(unsigned index) const noexcept {
        index &= 31u;
        if (index == 15u) return data_[14];
        if (index >= 8u && index <= 11u) return static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(data_[index])));
        if (index == 28u) return packIrgb();
        if (index == 29u) return packIrgb();
        if (index == 31u) return leadingCount_;
        return data_[index];
    }
    std::uint32_t readControl(unsigned index) const noexcept {
        index &= 31u;
        return index == 31u ? flag_ : control_[index];
    }
    void writeData(unsigned index, std::uint32_t value) noexcept {
        index &= 31u;
        if (index >= 12u && index <= 14u) {
            data_[12] = data_[13]; data_[13] = data_[14]; data_[14] = value;
        } else if (index == 15u) {
            data_[12] = data_[13]; data_[13] = data_[14]; data_[14] = value;
        } else if (index == 28u) {
            data_[9] = static_cast<std::uint16_t>((value & 0x1Fu) << 7);
            data_[10] = static_cast<std::uint16_t>(((value >> 5) & 0x1Fu) << 7);
            data_[11] = static_cast<std::uint16_t>(((value >> 10) & 0x1Fu) << 7);
        } else if (index >= 8u && index <= 11u) {
            data_[index] = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(value)));
        } else if (index == 30u) {
            data_[30] = value;
            leadingCount_ = countLeading(value);
        } else if (index != 31u) data_[index] = value;
    }
    void writeControl(unsigned index, std::uint32_t value) noexcept {
        index &= 31u;
        if (index == 31u) flag_ = value & 0x7FFFF000u;
        else control_[index] = value;
    }
    bool flagSet() const noexcept { return (flag_ & 0x80000000u) != 0; }

    unsigned execute(std::uint32_t command) noexcept {
        flag_ = 0;
        const bool sf = (command & (1u << 19)) != 0;
        const unsigned shift = sf ? 12u : 0u;
        const unsigned op = command & 0x3Fu;
        const auto finish = [&](unsigned cycles) { if ((flag_ & 0x7F87E000u) != 0u) flag_ |= 0x80000000u; return cycles; };
        switch (op) {
        case 0x06: // NCLIP
            data_[24] = static_cast<std::uint32_t>(
                static_cast<std::int64_t>(sx(data_[12])) * (sy(data_[13]) - sy(data_[14])) +
                static_cast<std::int64_t>(sx(data_[13])) * (sy(data_[14]) - sy(data_[12])) +
                static_cast<std::int64_t>(sx(data_[14])) * (sy(data_[12]) - sy(data_[13])));
            return finish(8);
        case 0x0C: // OP
            opCross(command, shift); return finish(6);
        case 0x10: // DPCS (initial far-color interpolation for RGBC)
            depthCue(command, shift, false, data_[6]); return finish(8);
        case 0x11: // INTPL
            depthCue(command, shift, true); return finish(8);
        case 0x12: // MVMVA
            multiplyVectorMatrix(command, shift); return finish(8);
        case 0x13: // NCDS
            normalColor(0u, shift, command, true); return finish(17);
        case 0x14: // CDP
            colorDepthCue(shift, command); return finish(13);
        case 0x16: // NCDT
            for (unsigned v=0; v<3u; ++v) normalColor(v, shift, command, true);
            return finish(44);
        case 0x1B: // NCCS
            normalColor(0u, shift, command); return finish(17);
        case 0x1C: // CC
            colorColor(shift, command); return finish(11);
        case 0x29: // DCPL
            depthCueLight(shift, command); return finish(8);
        case 0x1E: // NCS
            normalColor(0u, shift, command); return finish(14);
        case 0x20: // NCT
            for (unsigned v=0; v<3u; ++v) normalColor(v, shift, command);
            return finish(30);
        case 0x2A: { // DPCT - depth cue RGB0/RGB1/RGB2 FIFO entries
            const std::array<std::uint32_t,3> source{{data_[20],data_[21],data_[22]}};
            for (const auto rgb : source) depthCue(command, shift, false, rgb);
            return finish(17);
        }
        case 0x28: // SQR
            for (unsigned i=1;i<=3;++i) setMacIr(i, static_cast<std::int64_t>(ir(i))*ir(i), shift, false);
            return finish(5);
        case 0x2D: // AVSZ3
            averageZ(3); return finish(5);
        case 0x2E: // AVSZ4
            averageZ(4); return finish(6);
        case 0x3D: // GPF
            for (unsigned i=1;i<=3;++i) setMacIr(i, static_cast<std::int64_t>(ir(0))*color(i), shift, false);
            pushColor(); return finish(5);
        case 0x3F: // NCCT
            for (unsigned v=0; v<3u; ++v) normalColor(v, shift, command);
            return finish(39);
        case 0x3E: // GPL
            for (unsigned i=1;i<=3;++i) setMacIr(i, static_cast<std::int64_t>(mac(i)) + (static_cast<std::int64_t>(ir(0))*color(i) * (std::int64_t{1} << shift)), shift, false);
            pushColor(); return finish(5);
        case 0x01: // RTPS
            transformVertex(0, shift, true); return finish(15);
        case 0x30: // RTPT
            transformVertex(0, shift, false);
            transformVertex(1, shift, false);
            transformVertex(2, shift, true);
            return finish(23);
        default:
            return finish(0);
        }
        return finish(1);
    }

private:
    std::array<std::uint32_t,32> data_{};
    std::array<std::uint32_t,32> control_{};
    std::uint32_t flag_ = 0;
    std::uint32_t leadingCount_ = 0;

    static std::int32_t sx(std::uint32_t v) noexcept { return static_cast<std::int16_t>(v); }
    static std::int32_t sy(std::uint32_t v) noexcept { return static_cast<std::int16_t>(v >> 16); }
    static std::int32_t clamp(std::int64_t v, std::int32_t lo, std::int32_t hi, std::uint32_t bit, std::uint32_t& flags) noexcept {
        if (v < lo) { flags |= bit; return lo; }
        if (v > hi) { flags |= bit; return hi; }
        return static_cast<std::int32_t>(v);
    }
    static std::uint32_t countLeading(std::uint32_t v) noexcept {
        const std::uint32_t x = (v & 0x80000000u) ? ~v : v;
        if (!x) return 32u;
#if defined(__GNUC__) || defined(__clang__)
        return static_cast<std::uint32_t>(__builtin_clz(x));
#else
        std::uint32_t n=0, mask=0x80000000u; while ((x&mask)==0u && n<32u) { ++n; mask>>=1; } return n;
#endif
    }
    std::int32_t ir(unsigned i) const noexcept { return static_cast<std::int16_t>(data_[8u+i]); }
    std::int32_t mac(unsigned i) const noexcept { return static_cast<std::int32_t>(data_[24u+i]); }
    std::int32_t color(unsigned i) const noexcept { return static_cast<std::int32_t>((data_[6] >> ((i-1u)*8u)) & 0xFFu); }
    std::uint32_t packIrgb() const noexcept {
        return (static_cast<std::uint32_t>(std::clamp(ir(1)>>7,0,31))) |
               (static_cast<std::uint32_t>(std::clamp(ir(2)>>7,0,31))<<5) |
               (static_cast<std::uint32_t>(std::clamp(ir(3)>>7,0,31))<<10);
    }
    void setMacIr(unsigned i, std::int64_t value, unsigned shift, bool lm) noexcept {
        // MAC1-3 are 44-bit accumulators. Detect overflow on the raw
        // accumulator BEFORE SF is applied; checking the shifted value hides
        // real hardware overflow whenever SF=12.
        const std::int64_t macMin = -(std::int64_t{1} << 43);
        const std::int64_t macMax = (std::int64_t{1} << 43) - 1;
        if (value > macMax) flag_ |= 1u << (30u - (i - 1u));
        if (value < macMin) flag_ |= 1u << (27u - (i - 1u));
        const std::int64_t shifted = value >> shift;
        data_[24u+i] = static_cast<std::uint32_t>(shifted);
        const std::int32_t low = lm ? 0 : -32768;
        const std::int32_t v = clamp(shifted, low, 32767, 1u << (24u-(i-1u)), flag_);
        data_[8u+i] = static_cast<std::uint16_t>(v);
    }
    std::uint32_t macColor() const noexcept {
        const auto r=static_cast<std::uint32_t>(std::clamp(mac(1)>>4,0,255));
        const auto g=static_cast<std::uint32_t>(std::clamp(mac(2)>>4,0,255));
        const auto b=static_cast<std::uint32_t>(std::clamp(mac(3)>>4,0,255));
        return (data_[6]&0xFF000000u)|(b<<16)|(g<<8)|r;
    }
    void pushColor() noexcept {
        data_[20]=data_[21]; data_[21]=data_[22];
        data_[22]=macColor();
    }
    void opCross(std::uint32_t command, unsigned shift) noexcept {
        const std::int32_t d1=static_cast<std::int16_t>(control_[0]);
        const std::int32_t d2=static_cast<std::int16_t>(control_[2]);
        const std::int32_t d3=static_cast<std::int16_t>(control_[4]);
        setMacIr(1, static_cast<std::int64_t>(d2)*ir(3)-static_cast<std::int64_t>(d3)*ir(2), shift, (command&(1u<<10))!=0);
        setMacIr(2, static_cast<std::int64_t>(d3)*ir(1)-static_cast<std::int64_t>(d1)*ir(3), shift, (command&(1u<<10))!=0);
        setMacIr(3, static_cast<std::int64_t>(d1)*ir(2)-static_cast<std::int64_t>(d2)*ir(1), shift, (command&(1u<<10))!=0);
    }
    void averageZ(unsigned count) noexcept {
        std::int64_t sum=0;
        const unsigned first=count==3 ? 17u : 16u;
        for(unsigned i=0;i<count;++i) sum += static_cast<std::uint16_t>(data_[first+i]);
        const std::int64_t mac0=sum*static_cast<std::int16_t>(control_[count==3?29:30]);
        data_[24]=static_cast<std::uint32_t>(mac0);
        data_[7]=static_cast<std::uint16_t>(clamp(mac0>>12,0,65535,1u<<18,flag_));
    }
    void depthCue(std::uint32_t command, unsigned shift, bool interpolate, std::uint32_t sourceColor = 0u) noexcept {
        if (interpolate) sourceColor = 0u;
        const std::int32_t far[3]={
            static_cast<std::int32_t>(control_[21]),
            static_cast<std::int32_t>(control_[22]),
            static_cast<std::int32_t>(control_[23])
        };
        const std::int64_t factor=std::clamp<std::int64_t>(ir(0),0,4096);
        for(unsigned i=1;i<=3;++i) {
            const std::int64_t source=interpolate
                ? static_cast<std::int64_t>(ir(i))
                : static_cast<std::int64_t>((sourceColor >> ((i-1u)*8u)) & 0xFFu)*16;
            const std::int64_t mac=(static_cast<std::int64_t>(far[i-1])*4096) +
                (source-static_cast<std::int64_t>(far[i-1]))*factor;
            setMacIr(i,mac,shift,(command&(1u<<10))!=0u);
        }
        pushColor();
    }
    std::int32_t matrixElement(unsigned matrix, unsigned row, unsigned col) const noexcept {
        const unsigned base = matrix == 0u ? 0u : (matrix == 1u ? 8u : 16u);
        if (row == 0u) {
            if (col == 0u) return static_cast<std::int16_t>(control_[base]);
            if (col == 1u) return static_cast<std::int16_t>(control_[base] >> 16);
            return static_cast<std::int16_t>(control_[base+1u]);
        }
        if (row == 1u) {
            if (col == 0u) return static_cast<std::int16_t>(control_[base+1u] >> 16);
            if (col == 1u) return static_cast<std::int16_t>(control_[base+2u]);
            return static_cast<std::int16_t>(control_[base+2u] >> 16);
        }
        if (col == 0u) return static_cast<std::int16_t>(control_[base+3u]);
        if (col == 1u) return static_cast<std::int16_t>(control_[base+3u] >> 16);
        return static_cast<std::int16_t>(control_[base+4u]);
    }
    void multiplyVectorMatrix(std::uint32_t command, unsigned shift) noexcept {
        const unsigned matrix = (command >> 17u) & 3u;
        const unsigned vector = (command >> 15u) & 3u;
        const unsigned translation = (command >> 13u) & 3u;
        const bool lm = (command & (1u << 10u)) != 0u;
        std::int32_t v[3]{};
        if (vector == 3u) {
            v[0]=ir(1); v[1]=ir(2); v[2]=ir(3);
        } else {
            const unsigned base=vector*2u;
            v[0]=static_cast<std::int16_t>(data_[base]);
            v[1]=static_cast<std::int16_t>(data_[base]>>16);
            v[2]=static_cast<std::int16_t>(data_[base+1u]);
        }
        std::int32_t t[3]{};
        if (translation == 0u || translation == 1u || translation == 2u) {
            const unsigned base=translation==0u?5u:(translation==1u?13u:21u);
            for(unsigned i=0;i<3u;++i) t[i]=static_cast<std::int32_t>(control_[base+i]);
        }
        for(unsigned row=0;row<3u;++row) {
            std::int64_t sum=static_cast<std::int64_t>(t[row])*4096;
            if(matrix<3u) for(unsigned col=0;col<3u;++col)
                sum += static_cast<std::int64_t>(matrixElement(matrix,row,col))*v[col];
            setMacIr(row+1u,sum,shift,lm);
        }
    }
    void normalColor(unsigned vertex, unsigned shift, std::uint32_t command, bool cue = false) noexcept {
        const std::uint32_t lm = command & (1u << 10u);
        const std::uint32_t vector = (vertex & 3u) << 15u;
        // Light matrix * input normal, without translation.
        multiplyVectorMatrix((1u << 17u) | vector | (3u << 13u) | lm, shift);
        // Color matrix * IR + background color.
        multiplyVectorMatrix((2u << 17u) | (3u << 15u) | (1u << 13u) | lm, shift);
        // Modulate RGBC by the resulting fixed-point intensity.
        for (unsigned i=1; i<=3u; ++i)
            setMacIr(i, static_cast<std::int64_t>(ir(i)) * color(i) * 16, shift, (command & (1u << 10u)) != 0u);
        if (cue) depthCue(command, shift, false, macColor());
        else pushColor();
    }
    void colorColor(unsigned shift, std::uint32_t command) noexcept {
        // CC: color matrix * current IR + background, then modulate RGBC.
        multiplyVectorMatrix((2u << 17u) | (3u << 15u) | (1u << 13u) |
                             (command & (1u << 10u)), shift);
        for (unsigned i=1; i<=3u; ++i)
            setMacIr(i, static_cast<std::int64_t>(ir(i)) * color(i) * 16,
                     shift, (command & (1u << 10u)) != 0u);
        pushColor();
    }
    void depthCueLight(unsigned shift, std::uint32_t command) noexcept {
        // DCPL: modulate RGBC by current IR, then interpolate toward far color.
        for (unsigned i=1; i<=3u; ++i)
            setMacIr(i, static_cast<std::int64_t>(ir(i)) * color(i) * 16,
                     shift, (command & (1u << 10u)) != 0u);
        depthCue(command, shift, false, macColor());
    }
    void colorDepthCue(unsigned shift, std::uint32_t command) noexcept {
        // CDP starts with the current IR vector: color matrix + background,
        // then modulates RGBC and performs the far-color interpolation.
        multiplyVectorMatrix((2u << 17u) | (3u << 15u) | (1u << 13u) |
                             (command & (1u << 10u)), shift);
        for (unsigned i=1; i<=3u; ++i)
            setMacIr(i, static_cast<std::int64_t>(ir(i)) * color(i) * 16,
                     shift, (command & (1u << 10u)) != 0u);
        depthCue(command, shift, false, macColor());
    }
    void transformVertex(unsigned v, unsigned shift, bool screen) noexcept {
        const unsigned base=v*2u;
        const std::int32_t x=static_cast<std::int16_t>(data_[base]);
        const std::int32_t y=static_cast<std::int16_t>(data_[base]>>16);
        const std::int32_t z=static_cast<std::int16_t>(data_[base+1u]);
        const std::int32_t vec[3]={x,y,z};
        const std::int32_t tr[3]={static_cast<std::int32_t>(control_[5]),static_cast<std::int32_t>(control_[6]),static_cast<std::int32_t>(control_[7])};
        for(unsigned row=0;row<3;++row) {
            std::int32_t m0=0, m1=0, m2=0;
            if (row == 0u) {
                m0=static_cast<std::int16_t>(control_[0]); m1=static_cast<std::int16_t>(control_[0]>>16); m2=static_cast<std::int16_t>(control_[1]);
            } else if (row == 1u) {
                m0=static_cast<std::int16_t>(control_[1]>>16); m1=static_cast<std::int16_t>(control_[2]); m2=static_cast<std::int16_t>(control_[2]>>16);
            } else {
                m0=static_cast<std::int16_t>(control_[3]); m1=static_cast<std::int16_t>(control_[3]>>16); m2=static_cast<std::int16_t>(control_[4]);
            }
            const std::int64_t sum=(static_cast<std::int64_t>(tr[row])*4096)+static_cast<std::int64_t>(m0)*vec[0]+static_cast<std::int64_t>(m1)*vec[1]+static_cast<std::int64_t>(m2)*vec[2];
            setMacIr(row+1u,sum,shift,false);
        }
        data_[16]=data_[17]; data_[17]=data_[18]; data_[18]=data_[19];
        const auto sz3=static_cast<std::uint16_t>(clamp(mac(3),0,65535,1u<<18,flag_));
        data_[19]=sz3;
        if (screen) {
            const std::int64_t h=static_cast<std::uint16_t>(control_[26]);
            const std::int64_t zc=std::max<std::int64_t>(1,sz3);
            const std::int64_t quotient=std::min<std::int64_t>(0x1FFFF,(h<<16)/zc);
            const std::int64_t sxMac=static_cast<std::int32_t>(control_[24]) + static_cast<std::int64_t>(ir(1))*quotient;
            const std::int64_t syMac=static_cast<std::int32_t>(control_[25]) + static_cast<std::int64_t>(ir(2))*quotient;
            data_[24]=static_cast<std::uint32_t>(sxMac);
            const auto px=clamp(sxMac>>16,-1024,1023,1u<<14,flag_);
            const auto py=clamp(syMac>>16,-1024,1023,1u<<13,flag_);
            data_[12]=data_[13]; data_[13]=data_[14];
            data_[14]=(static_cast<std::uint16_t>(px)&0xFFFFu)|(static_cast<std::uint32_t>(static_cast<std::uint16_t>(py))<<16);
            const std::int64_t dqa=static_cast<std::int16_t>(control_[27]);
            const std::int64_t dqb=static_cast<std::int32_t>(control_[28]);
            data_[24]=static_cast<std::uint32_t>(dqb+dqa*quotient);
            data_[8]=static_cast<std::uint16_t>(clamp((dqb+dqa*quotient)>>12,0,4096,1u<<12,flag_));
        }
    }
};

} // namespace nexus::ps1
