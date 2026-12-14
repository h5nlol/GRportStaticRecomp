#!/usr/bin/env python3
"""Analyse probe_cam.txt (GR_PROBE=1 float camera probe). usage: probe_cam_analyze.py file [t0 t1 ...]
Prints camera yaw (quaternion at guest cam+0xa0, unwrapped) per second and the total/steady rate for stick windows."""
import struct, sys, math
def load(p):
    rows=[]
    for l in open(p):
        w=l.split()
        if len(w)<19: continue
        t=float(w[0]); f=[struct.unpack('<f',int(x,16).to_bytes(4,'little'))[0] for x in w[3:]]
        rate=struct.unpack('<f',int(w[2][5:],16).to_bytes(4,'little'))[0]
        rows.append((t,rate,f))
    return rows
def yaw(f):  # quat at +0xa0 (index 8..11) x,y,z,w ; yaw about y (approx.)
    x,y,z,w=f[8:12]
    return 2*math.atan2(y,w)
def main():
    rows=load(sys.argv[1]); 
    ys=[]; prev=None; acc=0
    for t,r,f in rows:
        a=yaw(f)
        if prev is not None:
            d=a-prev
            while d>math.pi: d-=2*math.pi
            while d<-math.pi: d+=2*math.pi
            acc+=d
        prev=a; ys.append((t,acc,r,f))
    t0=ys[0][0]; n=len(ys)
    # per-second table
    import collections
    sec=collections.OrderedDict()
    for t,a,r,f in ys: sec[int(t)]=(a,r,f)
    keys=list(sec)
    print("sec yaw_deg  d/s  rate  step_q(+0x90 y)")
    last=None
    for k in keys:
        a,r,f=sec[k]
        print(k, f"{math.degrees(a):8.1f}", f"{math.degrees(a-last) if last is not None else 0:7.1f}", f"{r:.3f}", f"{f[5]:.4f}"); last=a
    print("calls:",n,"over",ys[-1][0]-t0,"s")
    # total rotation
    print("total yaw deg", math.degrees(ys[-1][1]))
main()
