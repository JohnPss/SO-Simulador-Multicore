#!/usr/bin/env python3
"""Compara o simulador C++ (./simulador) com o simulador de referência em Python
(refsim.py) em 189 cenários: métricas por processo, por núcleo, globais e timeline.
Uso: make && python3 scripts/verify/compare.py"""
import sys, os, csv, subprocess, itertools, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from refsim import parse_job, simulate

# Raiz do repositório: argumento opcional; por padrão, dois níveis acima deste script.
REPO = sys.argv[1] if len(sys.argv) > 1 else os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
SIM = os.path.join(REPO, 'simulador')
LP = os.path.join(REPO, 'workloads/lote_principal')
main = [os.path.join(LP, l.strip()) for l in open(os.path.join(LP, 'batch.list'))
        if l.strip() and not l.startswith('#')]
reg = [os.path.join(REPO, 'tests', f) for f in ('job1_soma.txt', 'job2_vetor.txt', 'job3_loop.txt')]
belady = [os.path.join(REPO, 'workloads/belady/belady_job.txt')]

def run_cpp(files, cores, pol, mode, Q, aging, mp, fr, cs=4, pf=20, wb=20, trace=False):
    d = tempfile.mkdtemp(dir=os.environ.get('TMPD', '/tmp'))
    cmd = [SIM, '--cores', str(cores), '--policy', pol, '--mode', mode, '--quantum', str(Q),
           '--mem-policy', mp, '--frames', str(fr), '--cs-cost', str(cs), '--pf-cost', str(pf),
           '--wb-cost', str(wb), '--out-dir', d, '--quiet'] + (['--no-aging'] if not aging else []) \
          + (['--trace'] if trace else []) + files
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    pr = list(csv.DictReader(open(os.path.join(d, 'processes.csv'))))
    co = list(csv.DictReader(open(os.path.join(d, 'cores.csv'))))
    sm = list(csv.DictReader(open(os.path.join(d, 'summary.csv'))))[0]
    tl = list(csv.DictReader(open(os.path.join(d, 'timeline.csv')))) if trace else None
    return pr, co, sm, tl

nfail = 0; ncase = 0
def check(name, files, **kw):
    global nfail, ncase
    ncase += 1
    jobs = [parse_job(f) for f in files]
    T, procs, C, mmu, tl = simulate(jobs, cores=kw['cores'], policy=kw['pol'],
        mode='p' if kw['mode'] == 'p' else 'np', Q=kw['Q'], aging=kw['aging'], mpol=kw['mp'],
        frames=kw['fr'], cs=kw.get('cs', 4), pf=kw.get('pf', 20), wb=kw.get('wb', 20))
    pr, co, sm, ctl = run_cpp(files, kw['cores'], kw['pol'], kw['mode'], kw['Q'], kw['aging'],
                              kw['mp'], kw['fr'], kw.get('cs', 4), kw.get('pf', 20), kw.get('wb', 20),
                              trace=kw.get('trace', False))
    errs = []
    if int(sm['makespan']) != T: errs.append(f'makespan {sm["makespan"]} vs ref {T}')
    for p, r in zip(procs, pr):
        exp = dict(completion_cycle=p.done, waiting_time=p.wait, response_time=p.first,
                   cpu_busy_cycles=p.busy, mem_stall_cycles=p.stall, ctx_switch_cycles=p.csc,
                   context_switches=p.ncs, migrations=p.mig, instructions_executed=p.insts,
                   page_hits=p.hits, page_faults=p.faults, swap_outs=p.swapouts,
                   dirty_writebacks=p.dwb)
        for k, v in exp.items():
            if int(r[k]) != v: errs.append(f'pid{p.pid} {k}: cpp={r[k]} ref={v}')
        if int(r['final_pc'], 16) != p.pc: errs.append(f'pid{p.pid} pc cpp={r["final_pc"]} ref={p.pc:#x}')
    for k, (c, r) in enumerate(zip(C, co)):
        for key, rk in (('busy', 'busy_cycles'), ('idle', 'idle_cycles'), ('cs', 'ctx_switch_cycles'),
                        ('stall', 'mem_stall_cycles'), ('insts', 'instructions_executed'),
                        ('ncs', 'context_switches')):
            if int(r[rk]) != c[key]: errs.append(f'core{k} {rk}: cpp={r[rk]} ref={c[key]}')
    # métricas globais recalculadas a partir do zero
    P = len(procs)
    awt = sum(p.wait for p in procs) / P; att = sum(p.done for p in procs) / P
    util = sum((c['busy'] + c['cs'] + c['stall']) / T for c in C) / len(C) * 100
    eff = sum(c['busy'] / T for c in C) / len(C) * 100
    thr = 1000 * P / T
    for k, v in (('avg_waiting_time', awt), ('avg_turnaround_time', att), ('avg_cpu_utilization', util),
                 ('avg_useful_efficiency', eff), ('throughput_per_1000_cycles', thr),
                 ('page_faults', mmu.faults), ('page_hits', mmu.hits), ('swap_outs', mmu.swapouts),
                 ('dirty_writebacks', mmu.dwb)):
        if abs(float(sm[k]) - v) > 1e-3: errs.append(f'global {k}: cpp={sm[k]} ref={v}')
    if ctl is not None:
        a = [(int(x['cycle']), int(x['core_id']), int(x['pid']), x['state']) for x in ctl]
        if a != tl: errs.append('timeline diverge')
    if errs:
        nfail += 1
        print(f'FALHA {name} {kw}:'); [print('   ', e) for e in errs[:15]]
    return T

if __name__ == '__main__':
    os.environ.setdefault('TMPD', '/tmp')
    for files, nm in ((reg, 'reg'), (main, 'main')):
        for cores, pol, mode in itertools.product((1, 2, 4, 8), ('fcfs', 'sjn', 'rr', 'priority'), ('np', 'p')):
            for mp, fr in (('lru', 64), ('fifo', 16), ('clock', 12), ('lru', 4064)):
                if nm == 'reg' and fr != 64: continue
                check(nm, files, cores=cores, pol=pol, mode=mode, Q=15, aging=True, mp=mp, fr=fr,
                      trace=(cores == 4 and fr == 64))
    for Q in (1, 5, 50):
        for pol in ('rr', 'priority', 'sjn'):
            check('Q', main, cores=4, pol=pol, mode='p', Q=Q, aging=True, mp='lru', fr=24)
    check('noaging', main, cores=2, pol='priority', mode='p', Q=15, aging=False, mp='lru', fr=64)
    check('cs0', main, cores=3, pol='rr', mode='p', Q=7, aging=True, mp='fifo', fr=8, cs=0, pf=0, wb=0)
    for fr in range(2, 8):
        for mp in ('fifo', 'lru', 'clock'):
            check('belady', belady, cores=1, pol='fcfs', mode='np', Q=15, aging=True, mp=mp, fr=fr)
    print(f'{ncase} cenarios, {nfail} falhas')
