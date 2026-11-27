#!/usr/bin/env python3
"""
Gerador de Workloads para o Simulador Multicore RISC 16-bits (SO - CEFET-MG).

Inclui:
1. Mini-assembler seguro para a ISA RISC 16-bits do baseline com validação
   estrita da armadilha do BEQ: em `7 Rd Rf1 Low`, o endereço de salto é
   `(Rf1 << 4) | Low`, logo `((target >> 4) & 0xF) == Rf1` é obrigatório.
2. Emulador fiel da ISA (16 bits) para calcular instruções executadas, ciclos
   úteis (1 para ALU/JUMP/BEQ/HALT, 2 para LOAD/STORE), páginas acessadas e
   valores esperados finais de registradores e memória `.data`.
3. Geração dos 16 jobs do lote principal (`workloads/lote_principal/`):
   - 01..04: Curtos CPU-bound (~20-45 insts, 1-2 páginas)
   - 05..08: Longos CPU-bound (~200-450 insts, 2 páginas; job06 com subestimativa SRTN)
   - 09..12: Memory-bound com Localidade Temporal (páginas quentes vs frias -> LRU/Clock >> FIFO)
   - 13..16: Memory-bound de Varredura / Alta Pressão (8-10 páginas c/ LOAD+STORE -> write-back/thrashing)
4. Geração de `batch.list` (ordenado para evidenciar efeito comboio no FCFS vs SJN)
   e `expected.json` (gabarito completo para auditoria).
"""

from __future__ import annotations

import argparse
import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple


# Opcodes da ISA RISC 16-bits (src/defines.hpp)
OP_LOAD = 0x1
OP_ADD = 0x2
OP_STORE = 0x3
OP_SUB = 0x4
OP_AND = 0x5
OP_OR = 0x6
OP_BEQ = 0x7
OP_JUMP = 0x8
OP_HALT = 0xF


@dataclass
class AsmInstruction:
    mnemonic: str
    args: Tuple
    comment: str = ""


class MiniAssembler:
    """Mini-assembler com suporte a rótulos e checagem rigorosa de BEQ e segmentos."""

    def __init__(self) -> None:
        self._items: List[Tuple[str, object]] = []  # ("label", name) | ("inst", AsmInstruction)
        self._data: Dict[int, Tuple[int, str]] = {}

    def label(self, name: str) -> None:
        self._items.append(("label", name))

    def load(self, rd: int, addr: int, comment: str = "") -> None:
        self._check_reg(rd)
        self._check_addr8(addr)
        self._items.append(("inst", AsmInstruction("LOAD", (rd, addr), comment)))

    def store(self, rd: int, addr: int, comment: str = "") -> None:
        self._check_reg(rd)
        self._check_addr8(addr)
        self._items.append(("inst", AsmInstruction("STORE", (rd, addr), comment)))

    def add(self, rd: int, rf1: int, rf2: int, comment: str = "") -> None:
        self._check_reg(rd, rf1, rf2)
        self._items.append(("inst", AsmInstruction("ADD", (rd, rf1, rf2), comment)))

    def sub(self, rd: int, rf1: int, rf2: int, comment: str = "") -> None:
        self._check_reg(rd, rf1, rf2)
        self._items.append(("inst", AsmInstruction("SUB", (rd, rf1, rf2), comment)))

    def band(self, rd: int, rf1: int, rf2: int, comment: str = "") -> None:
        self._check_reg(rd, rf1, rf2)
        self._items.append(("inst", AsmInstruction("AND", (rd, rf1, rf2), comment)))

    def bor(self, rd: int, rf1: int, rf2: int, comment: str = "") -> None:
        self._check_reg(rd, rf1, rf2)
        self._items.append(("inst", AsmInstruction("OR", (rd, rf1, rf2), comment)))

    def beq(self, rd: int, rf1: int, target_label: str, comment: str = "") -> None:
        self._check_reg(rd, rf1)
        self._items.append(("inst", AsmInstruction("BEQ", (rd, rf1, target_label), comment)))

    def jump(self, target_label: str, comment: str = "") -> None:
        self._items.append(("inst", AsmInstruction("JUMP", (target_label,), comment)))

    def halt(self, comment: str = "Fim do job") -> None:
        self._items.append(("inst", AsmInstruction("HALT", (), comment)))

    def data(self, addr: int, value: int, comment: str = "") -> None:
        self._check_addr8(addr)
        if addr in self._data:
            raise ValueError(f"Endereco .data duplicado: 0x{addr:02X}")
        self._data[addr] = (value & 0xFFFF, comment)

    @staticmethod
    def _check_reg(*regs: int) -> None:
        for r in regs:
            if not (0 <= r <= 7):
                raise ValueError(f"Registrador invalido: R{r} (esperado 0..7)")

    @staticmethod
    def _check_addr8(addr: int) -> None:
        if not (0 <= addr <= 0xFF):
            raise ValueError(f"Endereco de 8 bits fora da faixa: 0x{addr:X}")

    def assemble(self) -> Tuple[List[Tuple[int, str]], List[Tuple[int, int, str]]]:
        # Passo 1: resolver endereços dos rótulos
        labels: Dict[str, int] = {}
        pc = 0
        for kind, payload in self._items:
            if kind == "label":
                name = str(payload)
                if name in labels:
                    raise ValueError(f"Rotulo duplicado: {name}")
                labels[name] = pc
            else:
                pc += 1

        code_size = pc

        # Validar ausência de colisão .text vs .data
        for addr in sorted(self._data.keys()):
            if addr < code_size:
                raise ValueError(
                    f"Colisao .text/.data: variavel em 0x{addr:02X} dentro de .text [0x00..0x{code_size-1:02X}]"
                )

        # Passo 2: codificar palavras de 16 bits
        encoded: List[Tuple[int, str]] = []
        pc = 0
        for kind, payload in self._items:
            if kind != "inst":
                continue
            inst: AsmInstruction = payload  # type: ignore[assignment]
            m = inst.mnemonic
            a = inst.args
            if m == "LOAD":
                rd, addr = a
                word = (OP_LOAD << 12) | (rd << 8) | (addr & 0xFF)
                desc = f"LOAD  R{rd}, [0x{addr:02X}]"
            elif m == "STORE":
                rd, addr = a
                word = (OP_STORE << 12) | (rd << 8) | (addr & 0xFF)
                desc = f"STORE R{rd}, [0x{addr:02X}]"
            elif m == "ADD":
                rd, rf1, rf2 = a
                word = (OP_ADD << 12) | (rd << 8) | (rf1 << 4) | rf2
                desc = f"ADD   R{rd}, R{rf1}, R{rf2}"
            elif m == "SUB":
                rd, rf1, rf2 = a
                word = (OP_SUB << 12) | (rd << 8) | (rf1 << 4) | rf2
                desc = f"SUB   R{rd}, R{rf1}, R{rf2}"
            elif m == "AND":
                rd, rf1, rf2 = a
                word = (OP_AND << 12) | (rd << 8) | (rf1 << 4) | rf2
                desc = f"AND   R{rd}, R{rf1}, R{rf2}"
            elif m == "OR":
                rd, rf1, rf2 = a
                word = (OP_OR << 12) | (rd << 8) | (rf1 << 4) | rf2
                desc = f"OR    R{rd}, R{rf1}, R{rf2}"
            elif m == "BEQ":
                rd, rf1, target_label = a
                if target_label not in labels:
                    raise ValueError(f"Rotulo desconhecido em BEQ: {target_label}")
                target = labels[target_label]
                if not (0 <= target <= 0xFF):
                    raise ValueError(f"Alvo de BEQ fora de 8 bits: 0x{target:X}")
                # VALIDACAO CRITICA DA ARMADILHA DO BEQ!
                if ((target >> 4) & 0xF) != rf1:
                    raise ValueError(
                        f"ARMADILHA BEQ VIOLADA no PC=0x{pc:02X}: target '{target_label}'=0x{target:02X} "
                        f"exige Rf1=R{(target >> 4) & 0xF}, mas foi passado Rf1=R{rf1}!"
                    )
                word = (OP_BEQ << 12) | (rd << 8) | (rf1 << 4) | (target & 0xF)
                desc = f"BEQ   R{rd}, R{rf1}, 0x{target:02X} ({target_label})"
            elif m == "JUMP":
                (target_label,) = a
                if target_label not in labels:
                    raise ValueError(f"Rotulo desconhecido em JUMP: {target_label}")
                target = labels[target_label]
                if not (0 <= target <= 0xFFF):
                    raise ValueError(f"Alvo de JUMP fora de 12 bits: 0x{target:X}")
                word = (OP_JUMP << 12) | (target & 0xFFF)
                desc = f"JUMP  0x{target:03X} ({target_label})"
            elif m == "HALT":
                word = (OP_HALT << 12)
                desc = "HALT"
            else:
                raise ValueError(f"Mnemonico invalido: {m}")

            full_comment = f"{desc} | {inst.comment}" if inst.comment else desc
            encoded.append((word, f"[0x{pc:02X}] {full_comment}"))
            pc += 1

        data_entries = [
            (addr, val, cmt) for addr, (val, cmt) in sorted(self._data.items())
        ]
        return encoded, data_entries


def emulate_program(
    code: List[int],
    data_entries: List[Tuple[int, int, str]],
    max_steps: int = 50000,
    offset_bits: int = 4,
) -> Dict:
    """Emulador fiel da ISA RISC 16-bits para validação estática e cálculo de métricas."""
    code_size = len(code)
    max_addr = max([code_size - 1] + [a for a, _, _ in data_entries]) if code_size > 0 else 0
    block_size = 1 << offset_bits
    mem_size = ((max_addr // block_size) + 1) * block_size
    mem = [0] * mem_size
    for i, w in enumerate(code):
        mem[i] = w & 0xFFFF
    for addr, val, _ in data_entries:
        mem[addr] = val & 0xFFFF

    regs = [0] * 8
    pc = 0
    ir = 0
    inst_count = 0
    ram_accesses = 0  # igual a busyCycles no modelo multicore (1 fetch + 1 LOAD/STORE)
    pages_touched = set()
    data_pages_touched = set()
    halted = False

    for _ in range(max_steps):
        if pc < 0 or pc >= code_size:
            raise RuntimeError(f"Fetch fora de .text: PC=0x{pc:04X}, codeSize=0x{code_size:04X}")
        ir = mem[pc]
        pages_touched.add(pc >> offset_bits)
        ram_accesses += 1
        pc = (pc + 1) & 0xFFFF

        op = (ir >> 12) & 0xF
        rd = (ir >> 8) & 0xF
        rf1 = (ir >> 4) & 0xF
        rf2 = ir & 0xF
        addr8 = ir & 0xFF
        addr12 = ir & 0xFFF

        if op == OP_LOAD:
            if addr8 >= mem_size:
                raise RuntimeError(f"LOAD fora da memoria: 0x{addr8:02X}")
            regs[rd] = mem[addr8]
            pages_touched.add(addr8 >> offset_bits)
            data_pages_touched.add(addr8 >> offset_bits)
            ram_accesses += 1
        elif op == OP_STORE:
            if addr8 < code_size:
                raise RuntimeError(f"STORE ilegal em .text: 0x{addr8:02X} < codeSize 0x{code_size:02X}")
            if addr8 >= mem_size:
                raise RuntimeError(f"STORE fora da memoria: 0x{addr8:02X}")
            mem[addr8] = regs[rd] & 0xFFFF
            pages_touched.add(addr8 >> offset_bits)
            data_pages_touched.add(addr8 >> offset_bits)
            ram_accesses += 1
        elif op == OP_ADD:
            regs[rd] = (regs[rf1] + regs[rf2]) & 0xFFFF
        elif op == OP_SUB:
            regs[rd] = (regs[rf1] - regs[rf2]) & 0xFFFF
        elif op == OP_AND:
            regs[rd] = (regs[rf1] & regs[rf2]) & 0xFFFF
        elif op == OP_OR:
            regs[rd] = (regs[rf1] | regs[rf2]) & 0xFFFF
        elif op == OP_BEQ:
            if ((regs[rd] - regs[rf1]) & 0xFFFF) == 0:
                pc = addr8
        elif op == OP_JUMP:
            pc = addr12
        elif op == OP_HALT:
            inst_count += 1
            halted = True
            break
        else:
            raise RuntimeError(f"Opcode invalido: 0x{op:X}")

        inst_count += 1

    if not halted:
        raise RuntimeError(f"Programa excedeu {max_steps} instrucoes sem HALT!")

    final_data = {f"0x{addr:02X}": mem[addr] for addr, _, _ in data_entries}
    return {
        "halted": halted,
        "code_size": code_size,
        "logical_mem_size": mem_size,
        "instructions_executed": inst_count,
        "cpu_busy_cycles": ram_accesses,
        "baseline_clock_total": ram_accesses + 50,  # 1 acesso de disco (50 ciclos) no baseline
        "total_pages_touched": len(pages_touched),
        "data_pages_touched": sorted(data_pages_touched),
        "final_pc_logical": pc,
        "final_pc_baseline": pc + 512,
        "final_ir": ir,
        "final_regs": regs,
        "final_data": final_data,
    }


@dataclass
class JobSpec:
    filename: str
    title: str
    profile: str
    priority: int
    description: str
    assembler: MiniAssembler
    burst_override: Optional[int] = None  # Se None, usa cpu_busy_cycles exato do emulador


# ==============================================================================
# Perfis de Workloads (16 Jobs = 4 perfis x 4 jobs)
# ==============================================================================

def make_short_cpu_job(
    filename: str,
    title: str,
    priority: int,
    iterations: int,
    step_val: int,
    mask_val: int,
    mode: str,
) -> JobSpec:
    """Perfil 1: Curto CPU-bound (~20-45 instruções, 2 páginas: 0x00 code + 0x10 data)."""
    asm = MiniAssembler()
    # Trampolim para garantir alvo de BEQ em [0x00..0x0F] -> Rf1 = R0 = 0
    asm.jump("start", "Salta para inicio")
    asm.label("done")
    asm.store(4, 0x15, "Salva acumulador final")
    asm.halt()

    asm.label("start")
    asm.load(0, 0x10, "R0 = 0 (constante zero para BEQ)")
    asm.load(1, 0x11, "R1 = 1 (decremento)")
    asm.load(2, 0x12, "R2 = contador")
    asm.load(3, 0x13, "R3 = passo/constante")
    asm.load(4, 0x14, "R4 = acumulador inicial")
    asm.load(5, 0x16, "R5 = mascara logica")

    asm.label("loop")
    asm.beq(2, 0, "done", "Se R2 == 0, finaliza")
    if mode == "arith":
        asm.add(4, 4, 3, "R4 += passo")
        asm.add(4, 4, 2, "R4 += contador")
    elif mode == "logic":
        asm.bor(6, 4, 5, "R6 = R4 | mask")
        asm.add(4, 4, 3, "R4 += passo")
        asm.band(6, 6, 4, "R6 = R6 & R4")
    elif mode == "diff":
        asm.add(4, 4, 3, "R4 += passo")
        asm.sub(4, 4, 1, "R4 -= 1")
        asm.bor(6, 4, 5, "R6 = R4 | mask")
    else:  # accum
        asm.add(4, 4, 3, "R4 += passo")
        asm.add(6, 6, 4, "R6 += R4")
        asm.band(7, 6, 5, "R7 = R6 & mask")
    asm.sub(2, 2, 1, "R2--")
    asm.jump("loop", "Proxima iteracao")

    asm.data(0x10, 0x0000, "Zero")
    asm.data(0x11, 0x0001, "Decremento = 1")
    asm.data(0x12, iterations, f"Iteracoes = {iterations}")
    asm.data(0x13, step_val, f"Passo = {step_val}")
    asm.data(0x14, 0x0003, "Acumulador inicial")
    asm.data(0x15, 0x0000, "Resultado final")
    asm.data(0x16, mask_val, f"Mascara = 0x{mask_val:04X}")

    return JobSpec(
        filename=filename,
        title=title,
        profile="short_cpu",
        priority=priority,
        description=f"Curto CPU-bound ({mode}, {iterations} iteracoes, 2 paginas)",
        assembler=asm,
    )


def make_long_cpu_job(
    filename: str,
    title: str,
    priority: int,
    iterations: int,
    seed_a: int,
    seed_b: int,
    mask: int,
    variant: int,
    burst_override: Optional[int] = None,
) -> JobSpec:
    """Perfil 2: Longo CPU-bound (~200-450 instruções em loops ALU, exatamente 2 páginas)."""
    asm = MiniAssembler()
    # Cabe em exatamente 16 instrucoes (0x00..0x0F = pagina 0) e .data em 0x10..0x16 (pagina 1)
    asm.jump("start", "Salta para inicio")
    asm.label("done")
    asm.store(4, 0x15, "Salva acumulador principal")
    asm.halt()

    asm.label("start")
    asm.load(0, 0x10, "R0 = 0 (comparacao BEQ)")
    asm.load(1, 0x11, "R1 = 1 (decremento)")
    asm.load(2, 0x12, "R2 = contador")
    asm.load(3, 0x13, "R3 = constante A")
    asm.load(4, 0x14, "R4 = acumulador 1")
    asm.load(5, 0x16, "R5 = mascara")

    asm.label("loop")
    asm.beq(2, 0, "done", "Se R2 == 0, encerra")
    if variant == 1:
        asm.add(4, 4, 3, "R4 += A")
        asm.add(6, 6, 4, "R6 += R4")
        asm.band(7, 6, 5, "R7 = R6 & mask")
        asm.bor(4, 4, 7, "R4 |= R7")
    elif variant == 2:
        # Fibonacci-like (alterna R4 e R6)
        asm.add(7, 4, 6, "R7 = R4 + R6")
        asm.band(7, 7, 5, "R7 &= mask")
        asm.add(4, 6, 0, "R4 = R6")
        asm.add(6, 7, 3, "R6 = R7 + A")
    elif variant == 3:
        asm.add(4, 4, 2, "R4 += contador")
        asm.sub(6, 6, 3, "R6 -= A")
        asm.bor(7, 4, 6, "R7 = R4 | R6")
        asm.band(4, 7, 5, "R4 = R7 & mask")
    else:
        asm.add(4, 4, 3, "R4 += A")
        asm.add(6, 6, 2, "R6 += contador")
        asm.sub(7, 4, 6, "R7 = R4 - R6")
        asm.band(4, 7, 5, "R4 = R7 & mask")
    asm.sub(2, 2, 1, "R2--")
    asm.jump("loop", "Repete laco CPU-bound")

    asm.data(0x10, 0x0000, "Zero")
    asm.data(0x11, 0x0001, "Decremento = 1")
    asm.data(0x12, iterations, f"Iteracoes = {iterations}")
    asm.data(0x13, seed_a, f"Constante A = {seed_a}")
    asm.data(0x14, seed_b, f"Acumulador 1 inicial = {seed_b}")
    asm.data(0x15, 0x0000, "Saida final")
    asm.data(0x16, mask, f"Mascara = 0x{mask:04X}")

    return JobSpec(
        filename=filename,
        title=title,
        profile="long_cpu",
        priority=priority,
        description=f"Longo CPU-bound (variante {variant}, {iterations} iteracoes, 2 paginas)",
        assembler=asm,
        burst_override=burst_override,
    )


def make_locality_mem_job(
    filename: str,
    title: str,
    priority: int,
    iterations: int,
    hot_pages: List[int],
    cold_pages: List[int],
    seed: int,
) -> JobSpec:
    """
    Perfil 3: Memory-bound com Localidade Temporal.
    Acessa repetidamente 3-4 páginas quentes (ex.: 0x20, 0x30, 0x40) com LOAD e STORE,
    intercaladas com páginas frias ocasionais (ex.: 0x60, 0x70, 0x80).
    Projetado para que LRU e Clock superem claramente o FIFO!
    """
    assert len(hot_pages) == 3, "Esperado 3 paginas quentes"
    assert len(cold_pages) == 3, "Esperado 3 paginas frias"
    h0, h1, h2 = hot_pages
    c0, c1, c2 = cold_pages

    asm = MiniAssembler()
    asm.jump("start", "Salta para inicio")
    asm.label("done")
    asm.store(4, h0 + 2, "Salva resultado final na pagina quente 0")
    asm.halt()

    asm.label("start")
    asm.load(0, h0 + 0, "R0 = 0 (comparacao BEQ)")
    asm.load(1, h0 + 1, "R1 = 1 (decremento)")
    asm.load(2, h1 + 0, "R2 = contador de iteracoes")
    asm.load(4, h2 + 0, "R4 = acumulador")

    # Corpo do laço:
    # A cada iteração, acessa o conjunto quente (h0, h1, h2) 2x antes de tocar
    # uma página fria (c0), depois 2x quente -> c1, depois 2x quente -> c2!
    # Com pouca memória, FIFO evicta h0/h1/h2 (carregadas primeiro) quando chegam c0/c1/c2,
    # enquanto LRU e Clock mantêm h0/h1/h2 residentes e só substituem as frias!
    asm.label("loop")
    asm.beq(2, 0, "done", "Se R2 == 0, termina")

    # Fase A: reforço quente + 1 acesso frio c0
    asm.load(5, h0 + 3, "Hot 0 read")
    asm.load(6, h1 + 1, "Hot 1 read")
    asm.add(4, 4, 5, "R4 += Hot0")
    asm.load(7, h2 + 1, "Hot 2 read")
    asm.add(4, 4, 6, "R4 += Hot1")
    asm.store(4, h0 + 3, "Hot 0 write (dirty)")
    asm.load(5, c0 + 0, "Cold 0 read (pagina fria)")
    asm.add(4, 4, 5, "R4 += Cold0")

    # Fase B: reforço quente + 1 acesso frio c1
    asm.load(5, h0 + 3, "Hot 0 read")
    asm.load(6, h1 + 1, "Hot 1 read")
    asm.load(7, h2 + 1, "Hot 2 read")
    asm.add(4, 4, 7, "R4 += Hot2")
    asm.store(4, h1 + 1, "Hot 1 write (dirty)")
    asm.load(5, c1 + 0, "Cold 1 read (pagina fria)")
    asm.add(4, 4, 5, "R4 += Cold1")

    # Fase C: reforço quente + 1 acesso frio c2
    asm.load(5, h0 + 3, "Hot 0 read")
    asm.load(6, h1 + 1, "Hot 1 read")
    asm.load(7, h2 + 1, "Hot 2 read")
    asm.add(4, 4, 6, "R4 += Hot1")
    asm.store(4, h2 + 1, "Hot 2 write (dirty)")
    asm.load(5, c2 + 0, "Cold 2 read (pagina fria)")
    asm.add(4, 4, 5, "R4 += Cold2")

    asm.sub(2, 2, 1, "R2--")
    asm.jump("loop", "Repete padrao com localidade temporal")

    # .data inicia em >= 0x30 (codigo tem ~31 insts em 0x00..0x1F ou 0x00..0x2F)
    asm.data(h0 + 0, 0x0000, "Zero")
    asm.data(h0 + 1, 0x0001, "Decremento = 1")
    asm.data(h0 + 2, 0x0000, "Saida final")
    asm.data(h0 + 3, seed, f"Hot 0 valor inicial = {seed}")

    asm.data(h1 + 0, iterations, f"Iteracoes = {iterations}")
    asm.data(h1 + 1, (seed + 3) & 0xFFFF, "Hot 1 valor inicial")

    asm.data(h2 + 0, (seed + 7) & 0xFFFF, "Acumulador inicial")
    asm.data(h2 + 1, (seed + 11) & 0xFFFF, "Hot 2 valor inicial")

    asm.data(c0 + 0, (seed + 1) & 0xFFFF, "Cold 0 constante")
    asm.data(c1 + 0, (seed + 2) & 0xFFFF, "Cold 1 constante")
    asm.data(c2 + 0, (seed + 4) & 0xFFFF, "Cold 2 constante")

    return JobSpec(
        filename=filename,
        title=title,
        profile="mem_locality",
        priority=priority,
        description=(
            f"Memory-bound com localidade temporal (hot={[hex(p) for p in hot_pages]}, "
            f"cold={[hex(p) for p in cold_pages]}, {iterations} iteracoes)"
        ),
        assembler=asm,
    )


def make_streaming_mem_job(
    filename: str,
    title: str,
    priority: int,
    iterations: int,
    sweep_pages: List[int],
    seed: int,
) -> JobSpec:
    """
    Perfil 4: Memory-bound de Varredura / Alta Pressão.
    Varre 8-10 páginas distintas com LOAD + ADD + STORE em todas elas,
    estressando dirty write-backs, contenção de RAM compartilhada e thrashing.
    """
    assert 8 <= len(sweep_pages) <= 10, "Esperado 8 a 10 paginas de varredura"
    p0 = sweep_pages[0]

    asm = MiniAssembler()
    asm.jump("start", "Salta para inicio")
    asm.label("done")
    asm.store(4, p0 + 3, "Salva checksum final da varredura")
    asm.halt()

    asm.label("start")
    asm.load(0, p0 + 0, "R0 = 0 (comparacao BEQ)")
    asm.load(1, p0 + 1, "R1 = 1 (decremento)")
    asm.load(2, p0 + 2, "R2 = contador de passadas")
    asm.load(4, p0 + 4, "R4 = acumulador/checksum")

    asm.label("loop")
    asm.beq(2, 0, "done", "Se R2 == 0, finaliza varredura")
    for idx, page_base in enumerate(sweep_pages):
        off = 5 if idx == 0 else 0
        addr = page_base + off
        asm.load(5, addr, f"Varredura pagina {idx} (read 0x{addr:02X})")
        asm.add(4, 4, 5, f"Acumula pagina {idx}")
        asm.add(5, 5, 1, f"Incrementa dado pagina {idx}")
        asm.store(5, addr, f"Varredura pagina {idx} (dirty write 0x{addr:02X})")
    asm.sub(2, 2, 1, "R2--")
    asm.jump("loop", "Proxima passada de varredura")

    asm.data(p0 + 0, 0x0000, "Zero")
    asm.data(p0 + 1, 0x0001, "Decremento = 1")
    asm.data(p0 + 2, iterations, f"Passadas = {iterations}")
    asm.data(p0 + 3, 0x0000, "Checksum final")
    asm.data(p0 + 4, seed, f"Semente inicial = {seed}")

    for idx, page_base in enumerate(sweep_pages):
        off = 5 if idx == 0 else 0
        addr = page_base + off
        asm.data(addr, (seed + idx * 3 + 1) & 0xFFFF, f"Bloco de varredura {idx}")

    return JobSpec(
        filename=filename,
        title=title,
        profile="mem_streaming",
        priority=priority,
        description=(
            f"Memory-bound de varredura / alta pressao ({len(sweep_pages)} paginas "
            f"com LOAD+STORE, {iterations} passadas)"
        ),
        assembler=asm,
    )


def build_all_16_jobs() -> List[JobSpec]:
    jobs: List[JobSpec] = [
        # --- Perfil 1: 4 Curtos CPU-bound (01..04) ---
        make_short_cpu_job("job01_short_arith.txt", "Job 01 - Curto CPU (Aritmetico)", priority=1, iterations=3, step_val=7, mask_val=0x00FF, mode="arith"),
        make_short_cpu_job("job02_short_logic.txt", "Job 02 - Curto CPU (Logico)", priority=2, iterations=4, step_val=5, mask_val=0x00AA, mode="logic"),
        make_short_cpu_job("job03_short_diff.txt", "Job 03 - Curto CPU (Alternado)", priority=3, iterations=5, step_val=9, mask_val=0x00F0, mode="diff"),
        make_short_cpu_job("job04_short_accum.txt", "Job 04 - Curto CPU (Acumulador)", priority=4, iterations=5, step_val=4, mask_val=0x03FF, mode="accum"),

        # --- Perfil 2: 4 Longos CPU-bound (05..08) ---
        make_long_cpu_job("job05_long_cpu_heavy.txt", "Job 05 - Longo CPU (Pesado Pri 5)", priority=5, iterations=55, seed_a=13, seed_b=7, mask=0x0FFF, variant=1),
        # job06 tem @burst subestimado propositalmente (180 vs ~340 reais) para exercitar SRTN!
        make_long_cpu_job("job06_long_cpu_srtn.txt", "Job 06 - Longo CPU (Fibonacci-like SRTN)", priority=2, iterations=48, seed_a=3, seed_b=5, mask=0x07FF, variant=2, burst_override=180),
        make_long_cpu_job("job07_long_cpu_bitmix.txt", "Job 07 - Longo CPU (Bit-Mixing)", priority=3, iterations=38, seed_a=11, seed_b=19, mask=0x03FF, variant=3),
        make_long_cpu_job("job08_long_cpu_ultra.txt", "Job 08 - Longo CPU (Ultra Acumulador)", priority=4, iterations=58, seed_a=17, seed_b=9, mask=0x1FFF, variant=4),

        # --- Perfil 3: 4 Memory-bound com Localidade Temporal (09..12) ---
        # Código tem 30 instruções (0x00..0x1D -> páginas 0 e 1); .data começa em 0x30 (página 3)
        make_locality_mem_job("job09_mem_local_a.txt", "Job 09 - Memoria Localidade A", priority=1, iterations=6, hot_pages=[0x30, 0x40, 0x50], cold_pages=[0x70, 0x80, 0x90], seed=10),
        make_locality_mem_job("job10_mem_local_b.txt", "Job 10 - Memoria Localidade B", priority=2, iterations=7, hot_pages=[0x30, 0x40, 0x50], cold_pages=[0x80, 0x90, 0xA0], seed=21),
        make_locality_mem_job("job11_mem_local_c.txt", "Job 11 - Memoria Localidade C", priority=3, iterations=5, hot_pages=[0x30, 0x40, 0x60], cold_pages=[0x90, 0xA0, 0xB0], seed=33),
        make_locality_mem_job("job12_mem_local_d.txt", "Job 12 - Memoria Localidade D", priority=5, iterations=8, hot_pages=[0x30, 0x50, 0x60], cold_pages=[0xA0, 0xB0, 0xC0], seed=45),

        # --- Perfil 4: 4 Memory-bound de Varredura / Alta Pressão (13..16) ---
        # Código tem até 49 instruções (0x00..0x30 -> páginas 0..3); .data começa em 0x40 (página 4) até 0xD0!
        make_streaming_mem_job("job13_mem_stream_8p.txt", "Job 13 - Varredura Memoria 8 Paginas", priority=1, iterations=4, sweep_pages=[0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0], seed=5),
        make_streaming_mem_job("job14_mem_stream_9p.txt", "Job 14 - Varredura Memoria 9 Paginas", priority=2, iterations=4, sweep_pages=[0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0], seed=12),
        make_streaming_mem_job("job15_mem_stream_10p.txt", "Job 15 - Varredura Memoria 10 Paginas", priority=4, iterations=3, sweep_pages=[0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0], seed=23),
        make_streaming_mem_job("job16_mem_stream_heavy.txt", "Job 16 - Varredura Memoria Pesada 10 Paginas", priority=5, iterations=5, sweep_pages=[0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0], seed=37),
    ]
    return jobs


# Ordem estratégica do batch.list:
# Longos CPU-bound no início (evidenciam o efeito comboio do FCFS frente ao SJN/RR),
# seguidos de varredura de memória, curtos CPU-bound e localidade temporal.
BATCH_ORDER = [
    "job08_long_cpu_ultra.txt",
    "job05_long_cpu_heavy.txt",
    "job06_long_cpu_srtn.txt",
    "job07_long_cpu_bitmix.txt",
    "job16_mem_stream_heavy.txt",
    "job13_mem_stream_8p.txt",
    "job01_short_arith.txt",
    "job02_short_logic.txt",
    "job03_short_diff.txt",
    "job04_short_accum.txt",
    "job09_mem_local_a.txt",
    "job10_mem_local_b.txt",
    "job11_mem_local_c.txt",
    "job12_mem_local_d.txt",
    "job14_mem_stream_9p.txt",
    "job15_mem_stream_10p.txt",
]


def format_job_file(
    spec: JobSpec,
    encoded: List[Tuple[int, str]],
    data_entries: List[Tuple[int, int, str]],
    sim_info: Dict,
    declared_burst: int,
) -> str:
    lines: List[str] = [
        "// ===========================================================================",
        f"// {spec.title}",
        f"// Perfil: {spec.profile} | {spec.description}",
        f"// Instrucoes executadas: {sim_info['instructions_executed']} | "
        f"Ciclos CPU uteis: {sim_info['cpu_busy_cycles']} | "
        f"Paginas acessadas: {sim_info['total_pages_touched']}",
        "// ===========================================================================",
        f"// @priority {spec.priority}",
        f"// @burst {declared_burst}",
        "",
        ".text",
    ]
    for word, comment in encoded:
        lines.append(f"{word:04X} // {comment}")

    lines.append("")
    lines.append(".data")
    for addr, val, comment in data_entries:
        cmt = f" // {comment}" if comment else ""
        lines.append(f"{addr:02X} {val:04X}{cmt}")

    lines.append("")
    return "\n".join(lines)


def main() -> None:
    parser = argparse.ArgumentParser(description="Gera os 16 workloads do lote principal.")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("workloads/lote_principal"),
        help="Diretorio de destino (padrao: workloads/lote_principal)",
    )
    args = parser.parse_args()

    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)

    specs = build_all_16_jobs()
    spec_by_name = {s.filename: s for s in specs}
    assert set(BATCH_ORDER) == set(spec_by_name.keys()), "BATCH_ORDER deve conter exatamente os 16 jobs"

    expected_manifest: Dict[str, Dict] = {}

    print(f"{'Arquivo':<28} {'Perfil':<14} {'Prio':>4} {'Burst':>6} {'Insts':>6} {'Busy':>6} {'Code':>5} {'Pages':>5}")
    print("-" * 82)

    for spec in specs:
        encoded, data_entries = spec.assembler.assemble()
        code_words = [w for w, _ in encoded]
        sim_info = emulate_program(code_words, data_entries)
        declared_burst = spec.burst_override if spec.burst_override is not None else sim_info["cpu_busy_cycles"]

        content = format_job_file(spec, encoded, data_entries, sim_info, declared_burst)
        (out_dir / spec.filename).write_text(content, encoding="utf-8")

        expected_manifest[spec.filename] = {
            "title": spec.title,
            "profile": spec.profile,
            "priority": spec.priority,
            "declared_burst": declared_burst,
            "description": spec.description,
            **sim_info,
        }

        print(
            f"{spec.filename:<28} {spec.profile:<14} {spec.priority:>4} "
            f"{declared_burst:>6} {sim_info['instructions_executed']:>6} "
            f"{sim_info['cpu_busy_cycles']:>6} {sim_info['code_size']:>5} "
            f"{sim_info['total_pages_touched']:>5}"
        )

    # Escreve batch.list na ordem estratégica (comboio FCFS vs SJN)
    batch_lines = [
        "# Lote Experimental Principal — 16 Workloads (4 perfis x 4 jobs)",
        "# Ordem estrategica: longos CPU-bound primeiro para evidenciar efeito comboio no FCFS vs SJN",
    ] + BATCH_ORDER
    (out_dir / "batch.list").write_text("\n".join(batch_lines) + "\n", encoding="utf-8")

    # Escreve expected.json com gabarito completo
    (out_dir / "expected.json").write_text(
        json.dumps(
            {
                "batch_order": BATCH_ORDER,
                "jobs": expected_manifest,
            },
            indent=2,
            ensure_ascii=False,
        )
        + "\n",
        encoding="utf-8",
    )

    print(f"\nGerados {len(specs)} jobs + batch.list + expected.json em {out_dir}/")


if __name__ == "__main__":
    main()
