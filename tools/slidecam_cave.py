import struct, math
BASE=0x81069850; RET=0x81068E00; SIZE=134
def S(n): return n>>1, n&1   # (V, bit)
def hw(word): return struct.pack('<HH', word>>16, word&0xFFFF)
def f_(op, sd, sn=None, sm=None):
    pass
def vfp3(base, d, n, m):
    D=d&1;Vd=d>>1;N=n&1;Vn=n>>1;M=m&1;Vm=m>>1
    return hw(base|D<<22|Vn<<16|Vd<<12|N<<7|M<<5|Vm)
def vfp2(base, d, m):
    D=d&1;Vd=d>>1;M=m&1;Vm=m>>1
    return hw(base|D<<22|Vd<<12|M<<5|Vm)
vmul=lambda d,n,m:vfp3(0xEE200A00,d,n,m)
vmla=lambda d,n,m:vfp3(0xEE000A00,d,n,m)
vadd=lambda d,n,m:vfp3(0xEE300A00,d,n,m)
vmls=lambda d,n,m:vfp3(0xEE000A40,d,n,m)
vdiv=lambda d,n,m:vfp3(0xEE800A00,d,n,m)
vmov=lambda d,m:vfp2(0xEEB00A40,d,m)
vsqrt=lambda d,m:vfp2(0xEEB10AC0,d,m)
vcmp=lambda d,m:vfp2(0xEEB40A40,d,m)
vmrs=hw(0xEEF1FA10)
def vmov_s_r(sn,rt): return hw(0xEE000A10|(sn>>1)<<16|rt<<12|(sn&1)<<7)
def vldst(load, sd, imm):   # [sp, #imm] imm multiple of 4, signed
    U=1 if imm>=0 else 0; a=abs(imm)//4
    return hw(0xED000A00|U<<23|(sd&1)<<22|(1 if load else 0)<<20|13<<16|(sd>>1)<<12|a)
def vldstd(load, dd, imm):
    U=1 if imm>=0 else 0; a=abs(imm)//4
    return hw(0xED000B00|U<<23|(dd>>4)<<22|(1 if load else 0)<<20|13<<16|(dd&15)<<12|a)
def movw(rd,v): return movwt(0xF2400000,rd,v)
def movt(rd,v): return movwt(0xF2C00000,rd,v)
def movwt(base,rd,v):
    i=(v>>11)&1;imm4=(v>>12)&0xF;imm3=(v>>8)&7;imm8=v&0xFF
    w=base|i<<26|imm4<<16|imm3<<12|rd<<8|imm8
    return hw(w)
def bw(pc, tgt):
    off=tgt-(pc+4); assert off%2==0
    s=1 if off<0 else 0
    o=off & 0x1FFFFFF
    i1=(o>>23)&1;i2=(o>>22)&1;imm10=(o>>12)&0x3FF;imm11=(o>>1)&0x7FF
    j1=(~(i1^s))&1; j2=(~(i2^s))&1
    h1=0xF000|s<<10|imm10; h2=0x9000|j1<<13|j2<<11|imm11
    return struct.pack('<HH',h1,h2)
def blt(pc,tgt):
    off=(tgt-(pc+4))//2; assert -128<=off<128
    return struct.pack('<H',0xDB00|(off&0xFF))
def f32(x): return struct.unpack('<I',struct.pack('<f',x))[0]
COS=f32(math.cos(math.radians(10))); SIN=f32(math.sin(math.radians(10))); EPS=f32(1e-6)

def vmov_imm1(d): return hw(0xEEB70A00|(d&1)<<22|(d>>1)<<12)
VPUSH=hw(0xED2D8B06); VPOP=hw(0xECBD8B06)
def build():
    code=bytearray()
    def emit(b): code.extend(b)
    pc=lambda:BASE+len(code)
    emit(VPUSH)                                   # vpush {d8-d10}  (s16..s21 scratch; sp -= 24)
    for k in range(3): emit(vldst(True,16+k,0x60+24+4*k))   # s16..s18 = u = [sp_orig,#0x60]
    emit(vmul(19,0,16)); emit(vmla(19,1,17)); emit(vmla(19,2,18))      # s19 = d = q0.u
    emit(vmov_imm1(20)); emit(vmls(20,19,19))                            # s20 = 1 - d^2
    emit(movw(1,EPS&0xFFFF)); emit(movt(1,EPS>>16)); emit(vmov_s_r(21,1)); emit(vadd(20,20,21))  # + eps (never 0/neg)
    emit(vsqrt(20,20))
    emit(movw(1,COS&0xFFFF)); emit(movt(1,COS>>16)); emit(vmov_s_r(21,1)); emit(vdiv(20,21,20))  # s20 = K = cos10/sqrt(1-d^2+eps)
    emit(movw(1,SIN&0xFFFF)); emit(movt(1,SIN>>16)); emit(vmov_s_r(21,1)); emit(vmls(21,20,19))  # s21 = C = sin10 - K*d
    for k in range(3):
        emit(vmul(k,k,20)); emit(vmla(k,21,16+k))                        # s_k = K*q0_k + C*u_k
    emit(VPOP)
    emit(bytes.fromhex('e0ff4221'))                                       # vmla.f32 q9, q0, d2[0]  (displaced original)
    emit(bw(pc(),RET))
    n=len(code); assert n<=SIZE,(n,SIZE)
    while len(code)<SIZE: code+=bytes([0x00,0xbf])
    return bytes(code),n
if __name__=='__main__':
    c,n=build(); print(n,len(c)); print(c.hex())
