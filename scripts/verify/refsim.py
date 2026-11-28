#!/usr/bin/env python3
"""Simulador de referência independente (Python) do modelo de tempo descrito no
plano/notas. Escrito do zero para conferir as métricas do simulador C++."""
import sys, re, os
from collections import deque
RENEW = True

def parse_job(path):
    instr, data = [], []
    prio, burst = 3, 0
    in_data = False
    for line in open(path):
        if '//' in line:
            i = line.index('//')
            com = line[i+2:].split()
            for k, t in enumerate(com):
                if t.lower() == '@priority' and k+1 < len(com):
                    try: prio = min(5, max(1, int(com[k+1])))
                    except ValueError: pass
                if t.lower() == '@burst' and k+1 < len(com):
                    try:
                        b = int(com[k+1]); burst = b if b > 0 else 0
                    except ValueError: pass
            line = line[:i]
        line = line.strip()
        if not line: continue
        if line.lower() == '.data': in_data = True; continue
        if line.lower() == '.text': in_data = False; continue
        if not in_data:
            instr.append(int(line, 16) & 0xFFFF)
        else:
            p = line.split()
            if len(p) >= 2: data.append((int(p[0], 16), int(p[1], 16) & 0xFFFF))
            else: data.append((len(instr) + len(data), int(p[0], 16) & 0xFFFF))
    return dict(name=path, instr=instr, data=data, prio=prio, burst=burst)

class P:  # PCB
    pass

class MMU:
    def __init__(s, nframes, pol, bs, pf, wb):
        s.n, s.pol, s.bs, s.pf, s.wb = nframes, pol, bs, pf, wb
        s.fr = [None]*nframes   # dict(owner, blk, dirty, ref) ou None
        s.ram = [[0]*bs for _ in range(nframes)]
        s.fifo = deque(); s.seq = [0]*nframes; s.cnt = 0; s.hand = 0
        s.procs = {}
        s.hits = s.faults = s.swapouts = s.dwb = 0
    def touch(s, f):
        s.cnt += 1; s.seq[f] = s.cnt
    def victim(s):
        if s.pol == 'fifo':
            return s.fifo[0]
        if s.pol == 'lru':
            return min(range(s.n), key=lambda f: s.seq[f])
        # clock
        while True:
            i = s.hand; s.hand = (s.hand + 1) % s.n
            if s.fr[i]['ref']: s.fr[i]['ref'] = False
            else: return i
    def free(s, f):
        if f in s.fifo: s.fifo.remove(f)
        s.seq[f] = 0; s.fr[f] = None
    def access(s, p, addr, write, val=0):
        """retorna (ok, valor, stall)"""
        if addr >= p.memsize: return (False, 0, 0)
        if write and addr < p.code: return (False, 0, 0)
        blk, off = addr >> s.bsbits, addr & (s.bs-1)
        stall = 0
        if blk in p.pt:
            f = p.pt[blk]; s.hits += 1; p.hits += 1
            s.fr[f]['ref'] = True; s.touch(f)
        else:
            free = [i for i in range(s.n) if s.fr[i] is None]
            dirty = False
            if free: f = free[0]
            else:
                f = s.victim(); v = s.fr[f]; o = s.procs[v['owner']]
                if v['dirty']:
                    dirty = True; s.dwb += 1; o.dwb += 1
                    base = v['blk']*s.bs
                    for k in range(s.bs):
                        if base+k < len(o.swap): o.swap[base+k] = s.ram[f][k]
                del o.pt[v['blk']]; o.swapouts += 1; s.swapouts += 1
                s.free(f)
            base = blk*s.bs
            s.ram[f] = [p.swap[base+k] if base+k < len(p.swap) else 0 for k in range(s.bs)]
            s.fr[f] = dict(owner=p.pid, blk=blk, dirty=False, ref=True)
            p.pt[blk] = f; s.fifo.append(f); s.touch(f)
            s.faults += 1; p.faults += 1
            stall = s.pf + (s.wb if dirty else 0)
        if write:
            s.ram[f][off] = val; s.fr[f]['dirty'] = True; return (True, val, stall)
        return (True, s.ram[f][off], stall)
    def release(s, p):
        for f in range(s.n):
            v = s.fr[f]
            if v and v['owner'] == p.pid:
                if v['dirty']:
                    base = v['blk']*s.bs
                    for k in range(s.bs):
                        if base+k < len(p.swap): p.swap[base+k] = s.ram[f][k]
                s.free(f)
        p.pt = {}

def step(p, mmu):
    """Executa 1 instrução de forma atômica. Retorna (busy, stall, halted, error)."""
    busy = stall = 0
    pc = p.pc
    if pc >= p.code:
        return (0, 0, True, True)
    ok, ir, st = mmu.access(p, pc, False)
    if not ok: return (0, 0, True, True)
    busy += 1; stall += st
    p.pc = (pc + 1) & 0xFFFF
    op, rd, r1, r2 = ir >> 12, (ir >> 8) & 0xF, (ir >> 4) & 0xF, ir & 0xF
    addr = ir & 0xFF
    R = p.R
    if op == 1:
        ok, v, st = mmu.access(p, addr, False)
        if not ok: return (busy, stall, True, True)
        busy += 1; stall += st; R[rd] = v
    elif op == 3:
        ok, v, st = mmu.access(p, addr, True, R[rd])
        if not ok: return (busy, stall, True, True)
        busy += 1; stall += st
    elif op in (2, 4, 5, 6):
        a, b = R[r1], R[r2]
        R[rd] = {2: a+b, 4: a-b, 5: a & b, 6: a | b}[op] & 0xFFFF
    elif op == 7:
        if R[rd] == R[r1]: p.pc = addr
    elif op == 8:
        p.pc = ir & 0xFFF
    elif op == 0xF:
        return (busy, stall, True, False)
    else:
        return (busy, stall, True, True)
    return (busy, stall, False, False)

def simulate(jobs, cores=4, policy='fcfs', mode='np', Q=15, aging=True, aint=30,
             cs=4, mpol='lru', frames=64, obits=4, pf=20, wb=20):
    bs = 1 << obits
    mmu = MMU(frames, mpol, bs, pf, wb); mmu.bsbits = obits
    procs = []
    for i, j in enumerate(jobs):
        p = P(); p.pid = i+1; p.name = j['name']; p.prio = p.eff = j['prio']
        p.code = len(j['instr']); p.est = j['burst'] if j['burst'] > 0 else max(1, p.code)
        p.rem = p.est; mx = max(bs, p.code, max([a+1 for a, _ in j['data']], default=0))
        p.memsize = ((mx + bs - 1)//bs)*bs
        p.swap = [0]*p.memsize
        for k, w in enumerate(j['instr']): p.swap[k] = w
        for a, v in j['data']:
            if a < p.memsize: p.swap[a] = v
        p.pt = {}; p.R = [0]*8; p.pc = 0
        p.state = 'READY'; p.wait = p.busy = p.stall = p.csc = 0
        p.ncs = p.mig = p.insts = p.hits = p.faults = p.swapouts = p.dwb = 0
        p.first = -1; p.done = -1; p.q = 0; p.wsa = 0; p.last = -1; p.halted = p.err = False
        procs.append(p); mmu.procs[p.pid] = p
    ready = list(procs)
    pre = (mode == 'p')

    def best_idx():
        if policy in ('fcfs', 'rr'): return 0
        if policy == 'sjn':
            key = (lambda x: (x.rem if pre else x.est, x.pid))
            return min(range(len(ready)), key=lambda i: key(ready[i]))
        m = min(x.eff for x in ready)
        return next(i for i, x in enumerate(ready) if x.eff == m)

    def should_preempt(r):
        if not pre or not ready: return False
        if policy in ('fcfs', 'rr'): return r.q == 0
        if policy == 'sjn':
            b = min(ready, key=lambda x: (x.rem, x.pid))
            if b.rem < r.rem: return True
            return r.q == 0 and b.rem == r.rem and b.pid < r.pid
        m = min(x.eff for x in ready)
        return m < r.eff or (r.q == 0 and m <= r.eff)

    C = [dict(st='IDLE', cur=None, pend=None, warm=False, ex=0, sl=0, csl=0,
              busy=0, idle=0, cs=0, stall=0, insts=0, ncs=0, fin=None) for _ in range(cores)]

    def load(c, k, p):
        if p.last >= 0 and p.last != k: p.mig += 1
        c['cur'] = p; c['pend'] = None; c['st'] = 'RUN'; c['warm'] = True
        c['ex'] = c['sl'] = 0; c['fin'] = None

    def busy_cycle(c):
        p = c['cur']; c['busy'] += 1; p.busy += 1
        p.rem = p.est - p.busy if p.busy < p.est else 1
        if p.q > 0:
            p.q -= 1
            if p.q == 0: p.eff = p.prio

    def finalize(c):
        p = c['cur']; h, e = c['fin']
        if not e: c['insts'] += 1; p.insts += 1
        if h: p.halted = True
        if e: p.err = True
        c['fin'] = None

    t = 0
    tl = []
    while any(p.state != 'DONE' for p in procs):
        t += 1
        for k, c in enumerate(C):   # 1. preempção
            p = c['cur']
            if c['st'] == 'RUN' and p and c['ex'] == 0 and c['sl'] == 0 and c['fin'] is None \
               and not p.halted:
                if should_preempt(p):
                    p.state = 'READY'; p.last = k; p.eff = p.prio; p.wsa = 0
                    c['cur'] = None; c['st'] = 'IDLE'; ready.append(p)
                elif pre and p.q == 0 and RENEW:
                    p.q = Q
        for k, c in enumerate(C):   # 2. despacho
            if c['st'] == 'IDLE' and c['cur'] is None and c['pend'] is None and ready:
                p = ready.pop(best_idx()); p.state = 'RUN'; p.q = Q; p.wsa = 0
                if not c['warm']: load(c, k, p); continue
                c['ncs'] += 1; p.ncs += 1
                if cs == 0: load(c, k, p); continue
                c['pend'] = p; c['st'] = 'CS'; c['csl'] = cs
        for k, c in enumerate(C):   # 3. tick
            st = c['st']; pid = (c['cur'] or c['pend']).pid if (c['cur'] or c['pend']) else -1
            kind = 'IDLE'
            if st == 'IDLE':
                c['idle'] += 1
            elif st == 'CS':
                c['cs'] += 1; c['pend'].csc += 1; c['csl'] -= 1; kind = 'CONTEXT_SWITCH'
                if c['csl'] == 0: load(c, k, c['pend'])
            elif st == 'STALL':
                c['stall'] += 1; c['cur'].stall += 1; c['sl'] -= 1; kind = 'MEM_STALL'
                if c['sl'] == 0:
                    c['st'] = 'RUN'
                    if c['ex'] == 0: finalize(c)
            else:  # RUN
                p = c['cur']
                if p.first < 0: p.first = t - 1
                if c['ex'] == 0:
                    b, s, h, e = step(p, mmu); c['fin'] = (h, e)
                    if s > 0:
                        c['stall'] += 1; p.stall += 1; kind = 'MEM_STALL'
                        c['sl'] = s - 1; c['ex'] = b
                        if c['sl'] > 0: c['st'] = 'STALL'
                        elif c['ex'] == 0: finalize(c)
                    else:
                        busy_cycle(c); kind = 'RUNNING'
                        c['ex'] = max(b - 1, 0)
                        if c['ex'] == 0: finalize(c)
                else:
                    busy_cycle(c); kind = 'RUNNING'; c['ex'] -= 1
                    if c['ex'] == 0: finalize(c)
            tl.append((t, k, pid if kind != 'IDLE' else -1, kind))
        for p in procs:             # 4. espera + aging
            if p.state == 'READY': p.wait += 1
        if pre and policy == 'priority' and aging and aint > 0:
            for p in ready:
                p.wsa += 1
                if p.wsa >= aint: p.wsa = 0; p.eff = max(1, p.eff - 1)
        for k, c in enumerate(C):   # 5. término
            p = c['cur']
            if p and c['ex'] == 0 and c['sl'] == 0 and c['fin'] is None and p.halted:
                p.state = 'DONE'; p.done = t; p.last = k
                c['cur'] = None; c['st'] = 'IDLE'; mmu.release(p)
    return t, procs, C, mmu, tl

if __name__ == '__main__':
    pass
