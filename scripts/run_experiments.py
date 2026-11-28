#!/usr/bin/env python3
"""
Orquestrador Automatizado da Matriz Experimental (Simulador Multicore vs Baseline).

Executa toda a matriz definida em plano.md (secao 2.6) e salva os CSVs em `results/`:
  1. `results/baseline_singlecore.csv` + `results/baseline_summary.csv`:
     Baseline single-core (`./simulador --legacy`) sobre os 16 jobs do lote principal.
  1b. `results/exp0_calibration.csv`: multicore com 1 nucleo e custos zerados deve
     reproduzir EXATAMENTE os ciclos de RAM e as instrucoes do baseline (aborta se divergir).
  2. `results/exp1_multicore_sched.csv` (frames=64) e `results/exp1_multicore_sched_nopressure.csv`
     (frames=4064, sem substituicao de paginas):
     cores in {1, 2, 4, 8} x policy in {fcfs, sjn, rr, priority} x mode in {non-preemptive, preemptive}
     (Q=15, mem-policy=lru; --self-check em todos os cenarios).
  3. `results/exp_aging_comparison.csv`:
     priority preemptive (cores in {1, 2, 4}) comparando aging ON vs --no-aging,
     alem de `results/aging/{with_aging,no_aging}_4cores/`.
  4. `results/exp2_quantum.csv`:
     cores=4, frames=64, lru, policy in {rr, priority}, mode=preemptive, Q in {5, 10, 15, 25, 50, 100}.
  5. `results/exp3_memory.csv`:
     cores=4, (rr preemptive Q=15 e fcfs non-preemptive),
     frames in {8, 12, 16, 24, 32, 48, 64} x mem-policy in {fifo, lru, clock}
     (com --self-check sob pressao severa de memoria).
  6. `results/exp3_belady.csv`:
     `workloads/belady/belady_job.txt` (se existir) em cores=1, frames in {2..7}, fifo/lru/clock.
  7. `results/gantt/{fcfs,sjn,rr,priority}_4cores/`:
     Traces completos (`--trace`: timeline.csv, cores.csv, processes.csv) para Gantt e eficiencia.
"""

from __future__ import annotations

import argparse
import csv
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, List


def run_cmd(cmd: List[str], cwd: Path | None = None, capture: bool = False) -> subprocess.CompletedProcess:
    res = subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.PIPE if capture else None,
        text=True,
    )
    if res.returncode != 0:
        print(f"[ERRO] Comando falhou (exit {res.returncode}): {' '.join(cmd)}", file=sys.stderr)
        if capture and res.stderr:
            print(res.stderr, file=sys.stderr)
        if capture and res.stdout:
            print(res.stdout[-2000:], file=sys.stderr)
        sys.exit(res.returncode)
    return res


def run_baseline_singlecore(sim: Path, batch: Path, out_dir: Path) -> None:
    """Executa o modo --legacy sobre o lote principal e extrai metricas sequenciais."""
    print("[1/8] Executando Baseline Single-Core (--legacy)...")
    # Executa em diretório temporário para não poluir output.dat na raiz do repo
    sim_abs = sim.resolve()
    batch_abs = batch.resolve()
    with tempfile.TemporaryDirectory(prefix="so_legacy_") as tmpdir:
        proc = run_cmd(
            [str(sim_abs), "--legacy", "--batch", str(batch_abs)],
            cwd=Path(tmpdir),
            capture=True,
        )
        stdout = proc.stdout

    # Parse dos blocos de cada job impressos por BatchManager + Reporter
    job_headers = re.findall(r"Carregando Job (\d+): (.+?)\.\.\.", stdout)
    insts = [int(x) for x in re.findall(r"Instrucoes Executadas:\s*(\d+)", stdout)]
    ram_acc = [int(x) for x in re.findall(r"Acessos a Memoria \(RAM\):\s*(\d+)", stdout)]
    disk_acc = [int(x) for x in re.findall(r"Acessos ao Disco \(I/O\):\s*(\d+)", stdout)]
    clocks = [int(x) for x in re.findall(r"CLOCK TOTAL DESTE JOB:\s*(\d+)\s*ciclos", stdout)]

    n_jobs = len(job_headers)
    if not (n_jobs > 0 and n_jobs == len(insts) == len(ram_acc) == len(disk_acc) == len(clocks)):
        raise RuntimeError(
            f"Falha ao parsear saida do baseline (--legacy): headers={n_jobs}, "
            f"insts={len(insts)}, ram={len(ram_acc)}, disk={len(disk_acc)}, clocks={len(clocks)}"
        )

    rows: List[Dict] = []
    cum_clock = 0
    cum_ram = 0
    total_wait = 0
    total_turn = 0
    total_wait_nodisk = 0
    total_turn_nodisk = 0

    for idx in range(n_jobs):
        jid, jname = job_headers[idx]
        c_job = clocks[idx]
        r_job = ram_acc[idx]
        wait_c = cum_clock
        cum_clock += c_job
        turn_c = cum_clock

        wait_nd = cum_ram
        cum_ram += r_job
        turn_nd = cum_ram

        total_wait += wait_c
        total_turn += turn_c
        total_wait_nodisk += wait_nd
        total_turn_nodisk += turn_nd

        rows.append(
            {
                "job_id": int(jid),
                "job_name": Path(jname).name,
                "instructions_executed": insts[idx],
                "ram_accesses": r_job,
                "disk_accesses": disk_acc[idx],
                "clock_total": c_job,
                "seq_waiting_cycles": wait_c,
                "seq_turnaround_cycles": turn_c,
            }
        )

    per_job_csv = out_dir / "baseline_singlecore.csv"
    with per_job_csv.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(
            f,
            fieldnames=[
                "job_id",
                "job_name",
                "instructions_executed",
                "ram_accesses",
                "disk_accesses",
                "clock_total",
                "seq_waiting_cycles",
                "seq_turnaround_cycles",
            ],
        )
        writer.writeheader()
        writer.writerows(rows)

    makespan = cum_clock
    total_insts = sum(insts)
    total_ram = sum(ram_acc)
    total_disk = sum(disk_acc)

    summary_csv = out_dir / "baseline_summary.csv"
    with summary_csv.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(
            f,
            fieldnames=[
                "num_processes",
                "makespan",
                "makespan_ram_only",
                "total_instructions",
                "total_ram_accesses",
                "total_disk_accesses",
                "avg_waiting_time",
                "avg_turnaround_time",
                "avg_waiting_time_ram_only",
                "avg_turnaround_time_ram_only",
                "throughput_per_1000_cycles",
                "global_ipc",
            ],
        )
        writer.writeheader()
        writer.writerow(
            {
                "num_processes": n_jobs,
                "makespan": makespan,
                "makespan_ram_only": total_ram,
                "total_instructions": total_insts,
                "total_ram_accesses": total_ram,
                "total_disk_accesses": total_disk,
                "avg_waiting_time": f"{total_wait / n_jobs:.4f}",
                "avg_turnaround_time": f"{total_turn / n_jobs:.4f}",
                "avg_waiting_time_ram_only": f"{total_wait_nodisk / n_jobs:.4f}",
                "avg_turnaround_time_ram_only": f"{total_turn_nodisk / n_jobs:.4f}",
                "throughput_per_1000_cycles": f"{1000.0 * n_jobs / makespan:.4f}",
                "global_ipc": f"{total_insts / makespan:.4f}",
            }
        )

    print(
        f"    Baseline concluido: {n_jobs} jobs | makespan={makespan} ciclos "
        f"(RAM={total_ram}, Disco={total_disk}x50) | insts={total_insts}"
    )


def run_exp0_calibration(sim: Path, batch: Path, out_dir: Path) -> None:
    """Calibra o simulador multicore contra o baseline original.

    Com 1 nucleo, FCFS nao preemptivo, RAM inteira disponivel (4064 quadros) e
    custos de page fault / troca de contexto zerados, o makespan do multicore
    deve ser IDENTICO ao numero de ciclos de RAM do baseline (1 ciclo por acesso),
    e o total de instrucoes tambem. Aborta o bench se divergir.
    """
    print("[0/8] Calibracao: multicore (1 core, custos zerados) vs baseline (ciclos de RAM)...")
    csv_path = out_dir / "exp0_calibration.csv"
    if csv_path.exists():
        csv_path.unlink()
    tmp_run_dir = out_dir / "_tmp_run"
    run_cmd([
        str(sim), "--batch", str(batch), "--cores", "1", "--policy", "fcfs",
        "--mode", "non-preemptive", "--frames", "4064", "--mem-policy", "lru",
        "--cs-cost", "0", "--pf-cost", "0", "--wb-cost", "0",
        "--out-dir", str(tmp_run_dir), "--append-summary", str(csv_path),
        "--self-check", "--quiet",
    ])
    with (out_dir / "baseline_summary.csv").open(encoding="utf-8") as f:
        base = next(csv.DictReader(f))
    with csv_path.open(encoding="utf-8") as f:
        cal = next(csv.DictReader(f))
    ok = (int(cal["makespan"]) == int(base["makespan_ram_only"]) and
          int(cal["total_instructions"]) == int(base["total_instructions"]))
    print(f"    multicore makespan={cal['makespan']} vs baseline RAM={base['makespan_ram_only']} | "
          f"insts {cal['total_instructions']} vs {base['total_instructions']} -> {'OK' if ok else 'DIVERGENTE'}")
    if not ok:
        print("[ERRO] Calibracao contra o baseline falhou.", file=sys.stderr)
        sys.exit(1)


def run_exp1_multicore_sched(sim: Path, batch: Path, out_dir: Path,
                             frames: int = 64,
                             csv_name: str = "exp1_multicore_sched.csv",
                             label: str = "[2/8] Executando Exp 1") -> None:
    print(f"{label}: Multicore (1,2,4,8) x 4 Politicas x 2 Modos (frames={frames})...")
    csv_path = out_dir / csv_name
    if csv_path.exists():
        csv_path.unlink()

    cores_list = [1, 2, 4, 8]
    policies = ["fcfs", "sjn", "rr", "priority"]
    modes = ["non-preemptive", "preemptive"]
    tmp_run_dir = out_dir / "_tmp_run"

    count = 0
    for cores in cores_list:
        for policy in policies:
            for mode in modes:
                cmd = [
                    str(sim),
                    "--batch", str(batch),
                    "--cores", str(cores),
                    "--policy", policy,
                    "--mode", mode,
                    "--quantum", "15",
                    "--frames", str(frames),
                    "--mem-policy", "lru",
                    "--cs-cost", "4",
                    "--pf-cost", "20",
                    "--wb-cost", "20",
                    "--out-dir", str(tmp_run_dir),
                    "--append-summary", str(csv_path),
                    "--self-check",  # todo cenario e validado contra o baseline
                    "--quiet",
                ]
                run_cmd(cmd)
                count += 1
    print(f"    Exp 1 concluido: {count} cenarios salvos em {csv_path}")


def run_exp_aging(sim: Path, batch: Path, out_dir: Path) -> None:
    print("[3/8] Executando Exp 1c: Prioridade Preemptiva (Aging ON vs --no-aging)...")
    csv_path = out_dir / "exp_aging_comparison.csv"
    if csv_path.exists():
        csv_path.unlink()

    for cores in [1, 2, 4]:
        for use_aging in [True, False]:
            tag = "with_aging" if use_aging else "no_aging"
            run_dir = out_dir / "aging" / f"{tag}_{cores}cores"
            cmd = [
                str(sim),
                "--batch", str(batch),
                "--cores", str(cores),
                "--policy", "priority",
                "--mode", "preemptive",
                "--quantum", "15",
                "--aging-interval", "30",
                "--frames", "64",
                "--mem-policy", "lru",
                "--out-dir", str(run_dir),
                "--append-summary", str(csv_path),
                "--quiet",
            ]
            if not use_aging:
                cmd.append("--no-aging")
            if cores == 4:
                cmd.append("--self-check")
            run_cmd(cmd)
    print(f"    Comparacao Aging concluida em {csv_path}")


def run_exp2_quantum(sim: Path, batch: Path, out_dir: Path) -> None:
    print("[4/8] Executando Exp 2: Sensibilidade ao Quantum (Q = 5..100)...")
    csv_path = out_dir / "exp2_quantum.csv"
    if csv_path.exists():
        csv_path.unlink()

    tmp_run_dir = out_dir / "_tmp_run"
    quantums = [5, 10, 15, 25, 50, 100]
    policies = ["rr", "priority"]

    count = 0
    for policy in policies:
        for q in quantums:
            cmd = [
                str(sim),
                "--batch", str(batch),
                "--cores", "4",
                "--policy", policy,
                "--mode", "preemptive",
                "--quantum", str(q),
                "--frames", "64",
                "--mem-policy", "lru",
                "--cs-cost", "4",
                "--pf-cost", "20",
                "--wb-cost", "20",
                "--out-dir", str(tmp_run_dir),
                "--append-summary", str(csv_path),
                "--quiet",
            ]
            if q in (5, 15):
                cmd.append("--self-check")
            run_cmd(cmd)
            count += 1
    print(f"    Exp 2 concluido: {count} cenarios salvos em {csv_path}")


def run_exp3_memory(sim: Path, batch: Path, out_dir: Path) -> None:
    print("[5/8] Executando Exp 3: Gerenciamento de Memoria (FIFO vs LRU vs Clock)...")
    csv_path = out_dir / "exp3_memory.csv"
    if csv_path.exists():
        csv_path.unlink()

    tmp_run_dir = out_dir / "_tmp_run"
    frames_list = [8, 12, 16, 24, 32, 48, 64]
    mem_policies = ["fifo", "lru", "clock"]
    sched_configs = [("rr", "preemptive"), ("fcfs", "non-preemptive")]

    count = 0
    for policy, mode in sched_configs:
        for frames in frames_list:
            for mpol in mem_policies:
                cmd = [
                    str(sim),
                    "--batch", str(batch),
                    "--cores", "4",
                    "--policy", policy,
                    "--mode", mode,
                    "--quantum", "15",
                    "--frames", str(frames),
                    "--mem-policy", mpol,
                    "--cs-cost", "4",
                    "--pf-cost", "20",
                    "--wb-cost", "20",
                    "--out-dir", str(tmp_run_dir),
                    "--append-summary", str(csv_path),
                    "--quiet",
                ]
                # Valida integridade de dados sob swap intenso e dirty write-back!
                if policy == "rr" and frames in (8, 12):
                    cmd.append("--self-check")
                run_cmd(cmd)
                count += 1
    print(f"    Exp 3 concluido: {count} cenarios salvos em {csv_path}")


def run_exp3_belady(sim: Path, belady_job: Path, out_dir: Path) -> None:
    if not belady_job.exists():
        print(f"[6/8] Aviso: {belady_job} nao encontrado; pulando exp3_belady.csv.")
        return

    print("[6/8] Executando Exp 3b: Anomalia de Belady (frames 2..7, FIFO/LRU/Clock)...")
    csv_path = out_dir / "exp3_belady.csv"
    if csv_path.exists():
        csv_path.unlink()

    tmp_run_dir = out_dir / "_tmp_run"
    count = 0
    for frames in [2, 3, 4, 5, 6, 7]:
        for mpol in ["fifo", "lru", "clock"]:
            cmd = [
                str(sim),
                str(belady_job),
                "--cores", "1",
                "--policy", "fcfs",
                "--mode", "non-preemptive",
                "--frames", str(frames),
                "--mem-policy", mpol,
                "--cs-cost", "4",
                "--pf-cost", "20",
                "--wb-cost", "20",
                "--out-dir", str(tmp_run_dir),
                "--append-summary", str(csv_path),
                "--quiet",
            ]
            run_cmd(cmd)
            count += 1
    print(f"    Exp Belady concluido: {count} cenarios salvos em {csv_path}")


def run_gantt_traces(sim: Path, batch: Path, out_dir: Path) -> None:
    print("[7/8] Executando Traces de Gantt e Eficiencia por Nucleo (4 cores)...")
    gantt_scenarios = [
        ("fcfs_4cores", "fcfs", "non-preemptive", "64"),
        ("sjn_4cores", "sjn", "non-preemptive", "64"),
        ("rr_4cores", "rr", "preemptive", "64"),
        ("priority_4cores", "priority", "preemptive", "64"),
        ("rr_4cores_tightmem", "rr", "preemptive", "16"),
    ]
    for folder, policy, mode, frames in gantt_scenarios:
        target = out_dir / "gantt" / folder
        cmd = [
            str(sim),
            "--batch", str(batch),
            "--cores", "4",
            "--policy", policy,
            "--mode", mode,
            "--quantum", "15",
            "--frames", frames,
            "--mem-policy", "lru",
            "--cs-cost", "4",
            "--pf-cost", "20",
            "--wb-cost", "20",
            "--out-dir", str(target),
            "--trace",
            "--self-check",
            "--quiet",
        ]
        run_cmd(cmd)
    print(f"    Traces salvos em {out_dir / 'gantt'}/")


def main() -> None:
    parser = argparse.ArgumentParser(description="Executa toda a matriz experimental do simulador multicore.")
    parser.add_argument("--sim", type=Path, default=Path("./simulador"), help="Caminho para o executavel ./simulador")
    parser.add_argument("--batch", type=Path, default=Path("workloads/lote_principal/batch.list"), help="Manifesto do lote principal")
    parser.add_argument("--belady", type=Path, default=Path("workloads/belady/belady_job.txt"), help="Job da Anomalia de Belady")
    parser.add_argument("--out", type=Path, default=Path("results"), help="Diretorio raiz dos resultados CSV")
    args = parser.parse_args()

    if not args.sim.exists():
        print(f"Erro: executavel nao encontrado em {args.sim}. Compile com 'make' primeiro.", file=sys.stderr)
        sys.exit(1)
    args.sim = args.sim.resolve()
    if not args.batch.exists():
        print(f"Erro: manifesto de lote nao encontrado em {args.batch}.", file=sys.stderr)
        sys.exit(1)

    args.out.mkdir(parents=True, exist_ok=True)

    run_baseline_singlecore(args.sim, args.batch, args.out)
    run_exp0_calibration(args.sim, args.batch, args.out)
    run_exp1_multicore_sched(args.sim, args.batch, args.out)
    # Mesma matriz sem pressao de memoria (RAM inteira = 4064 quadros): isola o
    # efeito do escalonador/troca de contexto do efeito de substituicao de paginas.
    run_exp1_multicore_sched(args.sim, args.batch, args.out, frames=4064,
                             csv_name="exp1_multicore_sched_nopressure.csv",
                             label="[2b/8] Executando Exp 1b")
    run_exp_aging(args.sim, args.batch, args.out)
    run_exp2_quantum(args.sim, args.batch, args.out)
    run_exp3_memory(args.sim, args.batch, args.out)
    run_exp3_belady(args.sim, args.belady, args.out)
    run_gantt_traces(args.sim, args.batch, args.out)

    # Remove diretório temporário de execução intermediária para manter results/ limpo
    tmp_run_dir = args.out / "_tmp_run"
    if tmp_run_dir.exists():
        shutil.rmtree(tmp_run_dir, ignore_errors=True)

    print("\nTodos os experimentos concluidos com sucesso!")


if __name__ == "__main__":
    main()
