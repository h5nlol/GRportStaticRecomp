"""build + run the fp32 fast-path bit-exactness test (needs gcc on PATH). usage: python run.py [n_random]"""
import os, subprocess, sys
H = os.path.dirname(os.path.abspath(__file__))
exe = os.path.join(H, 't.exe' if os.name == 'nt' else 't')
subprocess.check_call(['gcc', '-O2', '-I', os.path.join(H, '..', '..', '..', 'runtime'), os.path.join(H, 'fp32_fast_test.c'), '-o', exe, '-lm'])
sys.exit(subprocess.call([exe] + sys.argv[1:]))
