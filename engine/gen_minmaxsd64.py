# Emit the lifted MINSD/MAXSD snippets for check_minmaxsd64.c (python3 gen_minmaxsd64.py > lifted_minmaxsd64.inc).
import sys;sys.path.insert(0,'.')
import lift_ext_simdfp as m
mx=m._minmax64(False,'c->xmm[6]','src');mn=m._minmax64(True,'c->xmm[6]','src')
print('static void lifted_max(SeCpu*c,uint64_t src){uint64_t a,b,t;'+mx+'}')
print('static void lifted_min(SeCpu*c,uint64_t src){uint64_t a,b,t;'+mn+'}')
