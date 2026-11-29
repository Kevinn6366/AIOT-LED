#include <stdint.h>
#include <cmath>
#include <cstdio>
#include <vector>

void qwen_qproj(uint64_t *, const uint64_t *, const uint64_t *, const uint64_t *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);
union FloatWord { uint32_t u; float f; };
static uint32_t bits(float value) {FloatWord v; v.f=value; return v.u;}
static float value(uint32_t bits) {FloatWord v; v.u=bits; return v.f;}

static bool run(unsigned width, unsigned rows, unsigned cols, unsigned fmt) {
    unsigned blocks=width/32, ws=fmt==2 ? width/2 : (blocks/4)*(fmt?17:9);
    unsigned xs=fmt==2 ? width/2 : blocks*5;
    unsigned input=rows*ws, output=input+cols*xs;
    unsigned pairs=(cols+1)/2;
    std::vector<uint64_t> mem(output+rows*pairs+1);
    for (unsigned r=0;r<rows;++r) {
        for (unsigned k=0;k<width;++k) {
            int q=(int)((r*3+k*11)% (fmt ? 255 : 16))-(fmt ? 127 : 8);
            if (fmt==2) mem[r*ws+k/2] |= (uint64_t)bits(q/8.f) << ((k%2)*32);
            else {
                unsigned i=k%32;
                unsigned header=r*ws+(k/128)*(fmt?17:9);
                unsigned pos=header+1+((k/32)%4)*(fmt?4:2)+(fmt?i/8:(i%16)/8);
                unsigned shift=(i%8)*8+(fmt?0:(i/16)*4);
                mem[pos] |= (uint64_t)(fmt ? (uint8_t)q : q+8) << shift;
                const uint16_t scales[]={0xb400,0xb000,0,0x3000,0x3400};
                mem[header]|=(uint64_t)scales[(r+k/32)%5] << (16*((k/32)%4));
            }
        }
    }
    for (unsigned c=0;c<cols;++c) for (unsigned k=0;k<width;++k) {
        int a=(int)((c*7+k*5)%253)-126;
        if (fmt==2) mem[input+c*xs+k/2] |= (uint64_t)bits(a/16.f)<<((k%2)*32);
        else {
            mem[input+c*xs+(k/32)*5+(k%32)/8] |= (uint64_t)(uint8_t)a<<((k%8)*8);
            mem[input+c*xs+(k/32)*5+4]=bits(((k/32)%3+1)/16.f);
        }
    }
    qwen_qproj(mem.data(),mem.data(),mem.data(),mem.data(),0,input,output,width,rows,cols,fmt);
    for (unsigned r=0;r<rows;++r) for (unsigned c=0;c<cols;++c) {
        double ref=0;
        for (unsigned k=0;k<width;++k) {
            int q=(int)((r*3+k*11)%(fmt?255:16))-(fmt?127:8);
            int a=(int)((c*7+k*5)%253)-126;
            ref+=fmt==2 ? q*a/128. : q*a*((int)((r+k/32)%5)-2)/8.*((k/32)%3+1)/16.;
        }
        float got=value(mem[output+r*pairs+c/2]>>(32*(c%2)));
        if (!std::isfinite(got) || std::fabs(ref-got)>0.001*(1+std::fabs(ref))) {
            std::printf("mismatch fmt=%u width=%u row=%u col=%u ref=%g got=%g\n",fmt,width,r,c,ref,got);
            return false;
        }
    }
    return mem[output+rows*pairs]==0;
}
// One nonzero product in each block exercises all four FP16 header lanes.
static bool half_scales() {
    const unsigned input=9, output=input+20;
    std::vector<uint64_t> mem(output+1,0);
    mem[0]=0x3c00800104000001ULL;
    for (unsigned b=0;b<4;++b) {
        mem[1+2*b]=0x8888888888888889ULL;
        mem[2+2*b]=0x8888888888888888ULL;
        mem[input+b*5+4]=bits(1.f);
    }
    const float expected[]={std::ldexp(1.f,-24),std::ldexp(1.f,-14),
                            -std::ldexp(1.f,-24),1.f};
    for (unsigned b=0;b<4;++b) {
        mem[input+b*5]=1;
        qwen_qproj(mem.data(),mem.data(),mem.data(),mem.data(),0,input,output,128,1,1,0);
        if (value(mem[output])!=expected[b]) return false;
        mem[input+b*5]=0;
    }
    return true;
}

// Give each simulated AXI master only its own quarter of the weights.
// This catches a silently aliased or swapped port even though board DDR is shared.
static bool four_row_ports() {
    const unsigned rows=64, input=rows*9, output=input+20;
    std::vector<uint64_t> port[4];
    for (unsigned i=0;i<4;++i) port[i].resize(output+rows+1);
    for (unsigned r=0;r<rows;++r) {
        unsigned owner=r/16;
        uint64_t nibble=9+owner;
        port[owner][r*9]=0x3c003c003c003c00ULL;
        for (unsigned w=1;w<9;++w) port[owner][r*9+w]=nibble*0x1111111111111111ULL;
    }
    for (unsigned b=0;b<4;++b) {
        for (unsigned p=0;p<4;++p) port[0][input+5*b+p]=0x0101010101010101ULL;
        port[0][input+5*b+4]=bits(1.f);
    }
    qwen_qproj(port[0].data(),port[2].data(),port[1].data(),port[3].data(),
               0,input,output,128,rows,1,0);
    for (unsigned r=0;r<rows;++r) if (value(port[0][output+r])!=128.f*(1+r/16)) return false;
    return true;
}

// A large positive and negative product bracket a subnormal. FP32
// partial sums lose the middle term. The exact dot must retain its bit.
static bool exact_cancellation() {
    const unsigned width=64, stride=32, rows=67;
    std::vector<uint64_t> mem(4096,0);
    unsigned input=stride*rows, output=input+2*stride;
    mem[input]=0x3c00ull<<32|0x7bff;
    mem[input+1]=0x7bff;
    mem[input+stride]=0xbc00ull<<32|0x7bff;
    mem[input+stride+1]=0x7bff;
    for (unsigned r=0;r<rows;++r) {
        mem[r*stride]=1ull<<32|0x7bff;
        mem[r*stride+1]=0xfbff;
    }
    qwen_qproj(mem.data(),mem.data(),mem.data(),mem.data(),0,input,output,width,rows,2,3);
    for (unsigned r=0;r<rows;++r)
        if (mem[output+r]!=0xb380000033800000ull) {std::printf("exact row %u: %08x %08x\n",r,(unsigned)mem[output+r],(unsigned)(mem[output+r]>>32)); return false;}
    return true;
}

// Four queries share one matrix. An even width not divisible by eight,
// 67 rows, and halfway-to-even values exercise row tails and output packing.
static bool exact_four_heads() {
    const unsigned width=18, stride=width/2, rows=67;
    const unsigned input=stride*rows, output=input+4*stride;
    std::vector<uint64_t> mem(output+rows*2+1,0);
    for (unsigned c=0;c<4;++c) {
        const uint64_t sign=c&1 ? 0x8000u : 0;
        const uint64_t one=(c&2) ? 0x4000u : 0x3c00u;
        mem[input+c*stride]=((sign|one)<<32)|(sign|one);
        mem[input+c*stride+1]=sign|one;
    }
    for (unsigned r=0;r<rows;++r) {
        mem[r*stride]=1ull<<32|0x3c00u;
        mem[r*stride+1]=(r&1) ? 2u : 0u;
    }
    qwen_qproj(mem.data(),mem.data(),mem.data(),mem.data(),0,input,output,width,rows,4,3);
    for (unsigned r=0;r<rows;++r) {
        uint32_t expected=(r&1) ? 0x3f800002u : 0x3f800000u;
        for (unsigned c=0;c<4;++c) {
            uint32_t got=mem[output+2*r+c/2]>>(32*(c%2));
            if (got!=((expected+(c&2 ? 0x00800000u : 0))|((c&1)<<31))) return false;
        }
    }
    return mem.back()==0;
}

int main() {
    if (!exact_four_heads() || !exact_cancellation()) return 1;
    if (!half_scales() || !four_row_ports()) return 1;
    for (unsigned c=1;c<=2;++c)
        if (!run(896,65,c,0)||!run(4864,7,c,0)||!run(896,67,c,1)||!run(512,64,c,2)) return 1;
    for (unsigned c=3;c<=4;++c)
        if (!run(896,65,c,0)||!run(4864,7,c,0)||!run(896,67,c,1)) return 1;
    std::puts("PASS Q4 Q8 FP32; one to four columns; tile tails and 4864-wide FFN");
}
