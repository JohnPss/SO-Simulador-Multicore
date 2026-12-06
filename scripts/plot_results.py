#!/usr/bin/env python3
"""
Gerador dos 6 Graficos Cientificos Padrao IEEE (PNG 300 DPI + PDF Vetorial).

Le os CSVs gerados por `scripts/run_experiments.py` em `results/` e salva em
`results/figures/`:
  - fig1_multicore_vs_baseline.{png,pdf}:
      Makespan, Speedup (vs execucao sequencial e vs baseline) e Throughput (1,2,4,8 cores vs Baseline).
  - fig2_schedulers_comparison.{png,pdf}:
      4 politicas x 2 modos em 4 cores, com 64 quadros e sem pressao de memoria (4064 quadros).
  - fig3_cpu_util_efficiency.{png,pdf}:
      Utilizacao Media da CPU e Eficiencia por Nucleo (barras empilhadas: Util / Stall / CS / Ocioso).
  - fig4_quantum_sensitivity.{png,pdf}:
      Sensibilidade ao Quantum (Q=5..100): Turnaround, Waiting Time e Trocas de Contexto.
  - fig5_memory_policies_belady.{png,pdf}:
      Page Faults e Hit Rate vs Quadros Fisicos (FIFO vs LRU vs Clock) + painel Anomalia de Belady.
  - fig6_gantt_4cores.{png,pdf}:
      Diagrama de Gantt em 4 nucleos comparando FCFS (efeito comboio), SJN e RR (preempcao).
"""

from __future__ import annotations

import argparse
import csv
from pathlib import Path
from typing import Dict, List, Tuple

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.patches as mpatches
import numpy as np


# Paleta Okabe-Ito (colorblind-friendly, alto contraste para impressao/PDF IEEE)
COLORS = {
    "blue": "#0072B2",
    "vermilion": "#D55E00",
    "green": "#009E73",
    "purple": "#CC79A7",
    "orange": "#E69F00",
    "sky": "#56B4E9",
    "yellow": "#F0E442",
    "black": "#222222",
    "gray": "#888888",
    "lightgray": "#D9D9D9",
}


def setup_ieee_style() -> None:
    plt.rcParams.update(
        {
            "font.family": "serif",
            "font.serif": ["DejaVu Serif", "Times New Roman", "Times"],
            "font.size": 8,
            "axes.titlesize": 8.5,
            "axes.titleweight": "bold",
            "axes.labelsize": 8,
            "xtick.labelsize": 7,
            "ytick.labelsize": 7,
            "legend.fontsize": 6.5,
            "legend.framealpha": 0.92,
            "axes.grid": True,
            "grid.linestyle": "--",
            "grid.alpha": 0.35,
            "axes.spines.top": False,
            "axes.spines.right": False,
            "figure.dpi": 150,
            "savefig.dpi": 300,
            "savefig.bbox": "tight",
            "pdf.fonttype": 42,
            "ps.fonttype": 42,
        }
    )


def read_csv_rows(path: Path) -> List[Dict[str, str]]:
    if not path.exists():
        return []
    with path.open("r", newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def save_figure(fig: plt.Figure, fig_dir: Path, stem: str) -> None:
    fig_dir.mkdir(parents=True, exist_ok=True)
    png_path = fig_dir / f"{stem}.png"
    pdf_path = fig_dir / f"{stem}.pdf"
    fig.savefig(png_path, dpi=300)
    # CreationDate fixo (None) torna o PDF byte-a-byte reprodutível entre execuções
    fig.savefig(pdf_path, metadata={"CreationDate": None})
    plt.close(fig)
    print(f"  [OK] {png_path} + {pdf_path}")


# ==============================================================================
# Fig. 1: Multicore (1, 2, 4, 8 cores) vs Baseline Single-Core
# ==============================================================================
def plot_fig1_multicore_vs_baseline(results_dir: Path, fig_dir: Path) -> None:
    exp1 = read_csv_rows(results_dir / "exp1_multicore_sched.csv")
    base = read_csv_rows(results_dir / "baseline_summary.csv")
    if not exp1:
        print("  [SKIP] fig1: exp1_multicore_sched.csv ausente.")
        return

    cores_vals = [1, 2, 4, 8]
    series_defs = [
        ("FCFS", "NON_PREEMPTIVE", "FCFS (NP)", COLORS["blue"], "o", "-"),
        ("SJN", "NON_PREEMPTIVE", "SJN (NP)", COLORS["green"], "s", "--"),
        ("RR", "PREEMPTIVE", "RR (Preempt., Q=15)", COLORS["vermilion"], "^", "-"),
        ("PRIORITY", "PREEMPTIVE", "Prioridade (Aging)", COLORS["purple"], "D", "-."),
    ]

    lookup: Dict[Tuple[int, str, str], Dict[str, str]] = {}
    for r in exp1:
        lookup[(int(r["cores"]), r["policy"], r["mode"])] = r

    base_makespan = float(base[0]["makespan"]) if base else None
    base_tp = float(base[0]["throughput_per_1000_cycles"]) if base else None

    fig, axes = plt.subplots(1, 3, figsize=(7.4, 2.5))

    # (a) Makespan vs Cores (+ linha do Baseline Single-Core)
    ax = axes[0]
    for pol, mode, label, col, mk, ls in series_defs:
        ys = [float(lookup[(c, pol, mode)]["makespan"]) for c in cores_vals if (c, pol, mode) in lookup]
        xs = [c for c in cores_vals if (c, pol, mode) in lookup]
        ax.plot(xs, ys, marker=mk, linestyle=ls, color=col, linewidth=1.7, markersize=5, label=label)
    if base_makespan is not None:
        ax.axhline(
            base_makespan,
            color=COLORS["black"],
            linestyle=":",
            linewidth=1.5,
            label="Baseline single-core (legado)",
        )
    ax.set_title("(a) Makespan vs. Núcleos")
    ax.set_xlabel("Número de Núcleos (n)")
    ax.set_ylabel("Makespan (ciclos)")
    ax.set_xticks(cores_vals)

    # (b) Speedup em relacao a uma referencia sequencial UNICA.
    # Usar o T(1) de cada politica como referencia gera speedups "superlineares"
    # (> n) para as politicas preemptivas, pois em 1 nucleo o RR com 64 quadros
    # sofre thrashing; isso mede o colapso da referencia, nao ganho paralelo.
    # Por isso S(n) = T_seq / T(n), com T_seq = melhor makespan sequencial do
    # simulador (1 nucleo, nao preemptivo), e uma curva extra contra o baseline.
    ax = axes[1]
    ax.plot(cores_vals, cores_vals, color=COLORS["gray"], linestyle="--", linewidth=1.2, label="Speedup ideal (S = n)")

    one_core = [float(r["makespan"]) for (c, _, _), r in lookup.items() if c == 1]
    t_seq = min(one_core) if one_core else None
    max_sp = 8.0
    if t_seq is not None:
        for pol, mode, label, col, mk, ls in series_defs:
            xs = [c for c in cores_vals if (c, pol, mode) in lookup]
            sp = [t_seq / float(lookup[(c, pol, mode)]["makespan"]) for c in xs]
            for c, v in zip(xs, sp):
                if v > c + 1e-9:
                    print(f"  [AVISO] fig1: speedup {v:.2f} > n={c} em {pol}/{mode}")
            ax.plot(xs, sp, marker=mk, linestyle=ls, color=col, linewidth=1.7, markersize=5, label=label)
    if base_makespan is not None:
        xs = [c for c in cores_vals if (c, "FCFS", "NON_PREEMPTIVE") in lookup]
        sp = [base_makespan / float(lookup[(c, "FCFS", "NON_PREEMPTIVE")]["makespan"]) for c in xs]
        ax.plot(xs, sp, marker="x", linestyle=":", color=COLORS["black"], linewidth=1.4, markersize=5,
                label="FCFS (NP) vs. baseline original")

    ax.set_title("(b) Speedup $S(n)$")
    ax.set_xlabel("Número de Núcleos (n)")
    ax.set_ylabel(r"$S(n) = T_{seq} / T(n)$")
    ax.set_xticks(cores_vals)
    ax.set_ylim(0.0, max_sp * 1.08)

    # (c) Throughput Global (processos / 1000 ciclos)
    ax = axes[2]
    for pol, mode, label, col, mk, ls in series_defs:
        xs = [c for c in cores_vals if (c, pol, mode) in lookup]
        ys = [float(lookup[(c, pol, mode)]["throughput_per_1000_cycles"]) for c in xs]
        ax.plot(xs, ys, marker=mk, linestyle=ls, color=col, linewidth=1.7, markersize=5, label=label)
    if base_tp is not None:
        ax.axhline(
            base_tp,
            color=COLORS["black"],
            linestyle=":",
            linewidth=1.5,
            label="_nolegend_",
        )
    ax.set_title("(c) Throughput global")
    ax.set_xlabel("Número de Núcleos (n)")
    ax.set_ylabel("Processos / 1.000 ciclos")
    ax.set_xticks(cores_vals)
    # Legenda unica abaixo dos paineis (evita cobrir as curvas)
    h0, l0 = axes[0].get_legend_handles_labels()
    h1, l1 = axes[1].get_legend_handles_labels()
    extra = [(h, l) for h, l in zip(h1, l1) if l not in l0]
    handles = h0 + [h for h, _ in extra]
    labels = l0 + [l for _, l in extra]
    fig.legend(handles, labels, loc="lower center", ncol=4, fontsize=6.8, frameon=False,
               bbox_to_anchor=(0.5, -0.01))
    fig.tight_layout(rect=[0, 0.13, 1, 1])
    save_figure(fig, fig_dir, "fig1_multicore_vs_baseline")


# ==============================================================================
# Fig. 2: 4 Politicas x 2 Modos em 4 Nucleos (AWT e ATT)
# ==============================================================================
def plot_fig2_schedulers_comparison(results_dir: Path, fig_dir: Path) -> None:
    exp1 = read_csv_rows(results_dir / "exp1_multicore_sched.csv")
    exp1_np = read_csv_rows(results_dir / "exp1_multicore_sched_nopressure.csv")
    if not exp1 or not exp1_np:
        print("  [SKIP] fig2: exp1_multicore_sched*.csv ausente.")
        return

    # 4 nucleos. O modo NP tem resultados identicos com 64 e 4.064 quadros (so as
    # 99 faltas compulsorias), entao cada grupo mostra 3 barras: NP, P com 64
    # quadros e P sem pressao de memoria. A diferenca entre as duas barras
    # preemptivas isola o custo da disputa por quadros.
    policies = ["FCFS", "SJN", "RR", "PRIORITY"]
    labels = ["FCFS", "SJN / SRTN", "RR", "Prioridade"]
    x = np.arange(len(policies))
    width = 0.27
    r64 = {(r["policy"], r["mode"]): r for r in exp1 if int(r["cores"]) == 4}
    rnp = {(r["policy"], r["mode"]): r for r in exp1_np if int(r["cores"]) == 4}
    for p in policies:
        assert r64[(p, "NON_PREEMPTIVE")]["avg_waiting_time"] == rnp[(p, "NON_PREEMPTIVE")]["avg_waiting_time"]

    fig, axes = plt.subplots(1, 2, figsize=(7.4, 2.5))
    for ax, key, title, ylabel in [
        (axes[0], "avg_waiting_time", "(a) AWT (4 núcleos)", "Tempo médio de espera (ciclos)"),
        (axes[1], "avg_turnaround_time", "(b) ATT (4 núcleos)", "Tempo médio de retorno (ciclos)"),
    ]:
        v_np = [float(r64[(p, "NON_PREEMPTIVE")][key]) for p in policies]
        v_p64 = [float(r64[(p, "PREEMPTIVE")][key]) for p in policies]
        v_pnp = [float(rnp[(p, "PREEMPTIVE")][key]) for p in policies]
        bars = [
            ax.bar(x - width, v_np, width, label="Não preemptivo", color=COLORS["blue"], edgecolor="black", linewidth=0.5),
            ax.bar(x, v_p64, width, label="Preemptivo, 64 quadros", color=COLORS["vermilion"], edgecolor="black", linewidth=0.5, hatch="//"),
            ax.bar(x + width, v_pnp, width, label="Preemptivo, 4.064 quadros", color=COLORS["sky"], edgecolor="black", linewidth=0.5, hatch=".."),
        ]
        ax.set_title(title)
        ax.set_ylabel(ylabel)
        ax.set_xticks(x)
        ax.set_xticklabels(labels)
        ax.set_ylim(0, max(v_np + v_p64 + v_pnp) * 1.15)
        x_offsets = [-1.5, 0.0, 2.0]
        for idx, group in enumerate(bars):
            for bar in group:
                h = bar.get_height()
                ax.annotate(f"{h:.0f}", xy=(bar.get_x() + bar.get_width() / 2, h), xytext=(x_offsets[idx], 2),
                            textcoords="offset points", ha="center", va="bottom", fontsize=5.1)
    h, l = axes[0].get_legend_handles_labels()
    fig.legend(h, l, loc="lower center", ncol=3, fontsize=6.8, frameon=False, bbox_to_anchor=(0.5, -0.01))
    fig.tight_layout(rect=[0, 0.08, 1, 1])
    save_figure(fig, fig_dir, "fig2_schedulers_comparison")


# ==============================================================================
# Fig. 3: Utilizacao Media da CPU e Eficiencia por Nucleo (Barras Empilhadas)
# ==============================================================================
def plot_fig3_cpu_util_efficiency(results_dir: Path, fig_dir: Path) -> None:
    rr_cores = read_csv_rows(results_dir / "gantt" / "rr_4cores" / "cores.csv")
    tight_cores = read_csv_rows(results_dir / "gantt" / "rr_4cores_tightmem" / "cores.csv")
    exp1 = read_csv_rows(results_dir / "exp1_multicore_sched.csv")

    if not rr_cores and not exp1:
        print("  [SKIP] fig3: dados de cores.csv e exp1 ausentes.")
        return

    fig, axes = plt.subplots(1, 2, figsize=(7.0, 2.7))

    # (a) Decomposição empilhada por núcleo (RR 4 cores: 64 frames vs 16 frames se disponível)
    ax = axes[0]
    plot_sets = []
    if rr_cores:
        for r in rr_cores:
            plot_sets.append((f"N{r['core_id']}\n(64q)", r))
    if tight_cores:
        for r in tight_cores:
            plot_sets.append((f"N{r['core_id']}\n(16q)", r))

    if plot_sets:
        x = np.arange(len(plot_sets))
        busy_pct, stall_pct, cs_pct, idle_pct = [], [], [], []
        for _, r in plot_sets:
            b = float(r["busy_cycles"])
            st = float(r["mem_stall_cycles"])
            cs = float(r["ctx_switch_cycles"])
            idl = float(r["idle_cycles"])
            tot = max(1.0, b + st + cs + idl)
            busy_pct.append(100.0 * b / tot)
            stall_pct.append(100.0 * st / tot)
            cs_pct.append(100.0 * cs / tot)
            idle_pct.append(100.0 * idl / tot)

        busy_arr = np.array(busy_pct)
        stall_arr = np.array(stall_pct)
        cs_arr = np.array(cs_pct)
        idle_arr = np.array(idle_pct)

        ax.bar(x, busy_arr, color=COLORS["green"], edgecolor="black", linewidth=0.4, label="Execução útil (busy)")
        ax.bar(x, stall_arr, bottom=busy_arr, color=COLORS["orange"], edgecolor="black", linewidth=0.4, label="Stall de memória (falta/WB)")
        ax.bar(x, cs_arr, bottom=busy_arr + stall_arr, color=COLORS["vermilion"], edgecolor="black", linewidth=0.4, label="Troca de contexto")
        ax.bar(x, idle_arr, bottom=busy_arr + stall_arr + cs_arr, color=COLORS["lightgray"], edgecolor="black", linewidth=0.4, label="Ocioso")

        if rr_cores and tight_cores:
            ax.axvline(len(rr_cores) - 0.5, color=COLORS["black"], linestyle="--", linewidth=1.0)
        ax.set_xticks(x)
        ax.set_xticklabels([lbl for lbl, _ in plot_sets], fontsize=6.3)
        ax.set_ylim(0, 108)
        ax.set_ylabel("Fração do Makespan (%)")
        ax.set_title("(a) Decomposição por núcleo (RR preempt., Q=15)")
        ax.legend(loc="upper center", ncol=2, fontsize=6.3, bbox_to_anchor=(0.5, -0.18))

    # (b) Utilização Total vs Eficiência Útil por número de núcleos
    ax = axes[1]
    if exp1:
        cores_vals = [1, 2, 4, 8]
        lookup = {(int(r["cores"]), r["policy"], r["mode"]): r for r in exp1}
        x = np.arange(len(cores_vals))
        w = 0.25

        util_rr = [float(lookup[(c, "RR", "PREEMPTIVE")]["avg_cpu_utilization"]) for c in cores_vals]
        eff_rr = [float(lookup[(c, "RR", "PREEMPTIVE")]["avg_useful_efficiency"]) for c in cores_vals]
        eff_fcfs = [float(lookup[(c, "FCFS", "NON_PREEMPTIVE")]["avg_useful_efficiency"]) for c in cores_vals]

        ax.bar(x - w, util_rr, w, color=COLORS["blue"], edgecolor="black", linewidth=0.5, label="Utilização (RR preempt.)")
        ax.bar(x, eff_rr, w, color=COLORS["green"], edgecolor="black", linewidth=0.5, label="Eficiência útil (RR preempt.)")
        ax.bar(x + w, eff_fcfs, w, color=COLORS["sky"], edgecolor="black", linewidth=0.5, hatch="//", label="Eficiência útil (FCFS NP)")

        ax.set_xticks(x)
        ax.set_xticklabels([f"{c} núcleo{'s' if c > 1 else ''}" for c in cores_vals])
        ax.set_ylim(0, 112)
        ax.set_ylabel("Percentual (%)")
        ax.set_title("(b) Utilização média vs. eficiência útil")
        ax.legend(loc="upper center", ncol=2, fontsize=6.3, bbox_to_anchor=(0.5, -0.18))

    fig.tight_layout()
    save_figure(fig, fig_dir, "fig3_cpu_util_efficiency")


# ==============================================================================
# Fig. 4: Sensibilidade ao Quantum (Q = 5..100)
# ==============================================================================
def plot_fig4_quantum_sensitivity(results_dir: Path, fig_dir: Path) -> None:
    rows = read_csv_rows(results_dir / "exp2_quantum.csv")
    if not rows:
        print("  [SKIP] fig4: exp2_quantum.csv ausente.")
        return

    rr_rows = sorted([r for r in rows if r["policy"] == "RR"], key=lambda r: int(r["quantum"]))
    pr_rows = sorted([r for r in rows if r["policy"] == "PRIORITY"], key=lambda r: int(r["quantum"]))

    fig, axes = plt.subplots(1, 2, figsize=(7.0, 2.6))

    # (a) Turnaround & Waiting Time vs Quantum
    ax = axes[0]
    if rr_rows:
        q_rr = [int(r["quantum"]) for r in rr_rows]
        ax.plot(q_rr, [float(r["avg_turnaround_time"]) for r in rr_rows], marker="o", color=COLORS["blue"], linewidth=1.7, label="RR — ATT (Retorno)")
        ax.plot(q_rr, [float(r["avg_waiting_time"]) for r in rr_rows], marker="s", linestyle="--", color=COLORS["sky"], linewidth=1.6, label="RR — AWT (Espera)")
    if pr_rows:
        q_pr = [int(r["quantum"]) for r in pr_rows]
        ax.plot(q_pr, [float(r["avg_turnaround_time"]) for r in pr_rows], marker="^", color=COLORS["vermilion"], linewidth=1.7, label="Prioridade — ATT (Retorno)")
        ax.plot(q_pr, [float(r["avg_waiting_time"]) for r in pr_rows], marker="D", linestyle="--", color=COLORS["orange"], linewidth=1.6, label="Prioridade — AWT (Espera)")

    ax.set_title("(a) Tempos médios vs. Q")
    ax.set_xlabel("Quantum Q (ciclos)")
    ax.set_ylabel("Tempo médio (ciclos)")
    ax.set_xscale("log")
    ax.set_xticks([5, 10, 15, 25, 50, 100])
    ax.get_xaxis().set_major_formatter(matplotlib.ticker.ScalarFormatter())
    ax.legend(loc="upper center", ncol=2, fontsize=6.3, bbox_to_anchor=(0.5, -0.27))

    # (b) Trocas de Contexto e Eficiência Útil vs Quantum
    ax = axes[1]
    ax2 = ax.twinx()
    ax2.spines["top"].set_visible(False)

    lines_l, lines_r = [], []
    if rr_rows:
        q_rr = [int(r["quantum"]) for r in rr_rows]
        lines_l += ax.plot(q_rr, [int(r["total_context_switches"]) for r in rr_rows], marker="o", color=COLORS["vermilion"], linewidth=1.8, label="RR — trocas de contexto")
        lines_r += ax2.plot(q_rr, [float(r["avg_useful_efficiency"]) for r in rr_rows], marker="s", linestyle=":", color=COLORS["green"], linewidth=1.8, label="RR — eficiência útil (%)")
    if pr_rows:
        q_pr = [int(r["quantum"]) for r in pr_rows]
        lines_l += ax.plot(q_pr, [int(r["total_context_switches"]) for r in pr_rows], marker="^", linestyle="--", color=COLORS["purple"], linewidth=1.6, label="Prioridade — trocas de contexto")

    ax.set_title("(b) Trocas e eficiência vs. Q")
    ax.set_xlabel("Quantum Q (ciclos)")
    ax.set_ylabel("Trocas de contexto", color=COLORS["vermilion"])
    ax2.set_ylabel("Eficiência útil (%)", color=COLORS["green"])
    ax.set_xscale("log")
    ax.set_xticks([5, 10, 15, 25, 50, 100])
    ax.get_xaxis().set_major_formatter(matplotlib.ticker.ScalarFormatter())

    all_lines = lines_l + lines_r
    ax.legend(all_lines, [l.get_label() for l in all_lines], loc="upper center", ncol=2, fontsize=6.3, bbox_to_anchor=(0.5, -0.27))

    fig.tight_layout()
    save_figure(fig, fig_dir, "fig4_quantum_sensitivity")


# ==============================================================================
# Fig. 5: Politicas de Memoria (FIFO vs LRU vs Clock) + Anomalia de Belady
# ==============================================================================
def plot_fig5_memory_policies_belady(results_dir: Path, fig_dir: Path) -> None:
    mem_rows = read_csv_rows(results_dir / "exp3_memory.csv")
    belady_rows = read_csv_rows(results_dir / "exp3_belady.csv")
    if not mem_rows:
        print("  [SKIP] fig5: exp3_memory.csv ausente.")
        return

    rr_mem = [r for r in mem_rows if r["policy"] == "RR"]
    has_belady = len(belady_rows) > 0
    ncols = 3 if has_belady else 2
    fig, axes = plt.subplots(1, ncols, figsize=(7.6 if has_belady else 6.0, 2.5))

    pol_styles = [
        ("FIFO", COLORS["vermilion"], "o", "-"),
        ("LRU", COLORS["blue"], "s", "-"),
        ("CLOCK", COLORS["green"], "^", "--"),
    ]

    # (a) Page Faults vs Quadros Físicos
    ax = axes[0]
    for mpol, col, mk, ls in pol_styles:
        sub = sorted([r for r in rr_mem if r["mem_policy"] == mpol], key=lambda r: int(r["frames"]))
        xs = [int(r["frames"]) for r in sub]
        ys = [int(r["page_faults"]) for r in sub]
        ax.plot(xs, ys, marker=mk, linestyle=ls, color=col, linewidth=1.8, markersize=5, label=mpol)
    ax.set_title("(a) Faltas de página (RR, n=4)")
    ax.set_xlabel("Quadros físicos (M)")
    ax.set_ylabel("Total de faltas de página")
    ax.set_xticks([8, 16, 24, 32, 48, 64])
    ax.legend(loc="upper right")

    # (b) Page Hit Rate (%) vs Quadros Físicos
    ax = axes[1]
    for mpol, col, mk, ls in pol_styles:
        sub = sorted([r for r in rr_mem if r["mem_policy"] == mpol], key=lambda r: int(r["frames"]))
        xs = [int(r["frames"]) for r in sub]
        ys = [float(r["page_hit_rate_pct"]) for r in sub]
        ax.plot(xs, ys, marker=mk, linestyle=ls, color=col, linewidth=1.8, markersize=5, label=mpol)
    ax.set_title("(b) Taxa de acerto (RR, n=4)")
    ax.set_xlabel("Quadros físicos (M)")
    ax.set_ylabel("Taxa de acerto (%)")
    ax.set_xticks([8, 16, 24, 32, 48, 64])
    ax.legend(loc="lower right")

    # (c) Anomalia de Belady (FIFO vs LRU vs Clock)
    if has_belady:
        ax = axes[2]
        for mpol, col, mk, ls in pol_styles:
            sub = sorted([r for r in belady_rows if r["mem_policy"] == mpol], key=lambda r: int(r["frames"]))
            xs = [int(r["frames"]) for r in sub]
            ys = [int(r["page_faults"]) for r in sub]
            ax.plot(xs, ys, marker=mk, linestyle=ls, color=col, linewidth=1.8, markersize=5, label=mpol)
            # Destaca salto anômalo no FIFO (faults(M+1) > faults(M))
            if mpol == "FIFO":
                for i in range(len(xs) - 1):
                    if ys[i + 1] > ys[i]:
                        ax.annotate(
                            f"Belady\n({xs[i]}→{xs[i+1]} quadros: {ys[i]}→{ys[i+1]})",
                            xy=(xs[i + 1], ys[i + 1]),
                            xytext=(xs[i + 1] + 0.35, ys[i + 1] + max(1, (max(ys) - min(ys)) * 0.12)),
                            arrowprops={"arrowstyle": "->", "color": COLORS["vermilion"], "lw": 1.2},
                            fontsize=6.3,
                            color=COLORS["vermilion"],
                            fontweight="bold",
                        )
                        break

        ax.set_title("(c) Anomalia de Belady")
        ax.set_xlabel("Quadros físicos (M)")
        ax.set_ylabel("Faltas de página")
        ax.set_xticks(sorted({int(r["frames"]) for r in belady_rows}))
        ax.legend(loc="lower left")

    fig.tight_layout()
    save_figure(fig, fig_dir, "fig5_memory_policies_belady")


# ==============================================================================
# Fig. 6: Diagrama de Gantt em 4 Nucleos (FCFS vs SJN vs RR)
# ==============================================================================
def compress_timeline(timeline_rows: List[Dict[str, str]]) -> Tuple[Dict[int, List[Tuple[int, int, int, str]]], int]:
    """Comprime eventos ciclo-a-ciclo em segmentos contíguos (start, dur, pid, state) por core."""
    by_core: Dict[int, List[Tuple[int, int, str]]] = {}
    max_cycle = 0
    for r in timeline_rows:
        cyc = int(r["cycle"])
        cid = int(r["core_id"])
        pid = int(r["pid"])
        st = r["state"]
        max_cycle = max(max_cycle, cyc)
        by_core.setdefault(cid, []).append((cyc, pid, st))

    segments: Dict[int, List[Tuple[int, int, int, str]]] = {}
    for cid, events in by_core.items():
        events.sort(key=lambda t: t[0])
        segs: List[Tuple[int, int, int, str]] = []
        for cyc, pid, st in events:
            if segs and segs[-1][2] == pid and segs[-1][3] == st and (segs[-1][0] + segs[-1][1] == cyc - 1):
                s0, dur, p0, st0 = segs[-1]
                segs[-1] = (s0, dur + 1, p0, st0)
            else:
                segs.append((cyc - 1, 1, pid, st))
        segments[cid] = segs
    return segments, max_cycle


def plot_fig6_gantt_4cores(results_dir: Path, fig_dir: Path) -> None:
    scenarios = [
        ("fcfs_4cores", "(a) FCFS Não Preemptivo — Efeito Comboio (jobs longos bloqueiam curtos)"),
        ("sjn_4cores", "(b) SJN Não Preemptivo — Jobs curtos executam primeiro"),
        ("rr_4cores", "(c) Round Robin Preemptivo (Q=15) — Compartilhamento justo com trocas de contexto"),
    ]

    loaded = []
    global_max_cycle = 0
    for folder, title in scenarios:
        tl_path = results_dir / "gantt" / folder / "timeline.csv"
        rows = read_csv_rows(tl_path)
        if not rows:
            print(f"  [SKIP] fig6: {tl_path} ausente.")
            return
        segs, max_c = compress_timeline(rows)
        global_max_cycle = max(global_max_cycle, max_c)
        loaded.append((title, segs, max_c))

    # Mapa de cores por PID (1..16) usando tab20
    cmap = plt.get_cmap("tab20")
    pid_colors = {pid: cmap((pid - 1) % 20) for pid in range(1, 21)}

    fig, axes = plt.subplots(3, 1, figsize=(7.4, 4.1), sharex=True)

    for ax, (title, segs, max_c) in zip(axes, loaded):
        core_ids = sorted(segs.keys())
        for cid in core_ids:
            y_pos = cid * 10
            for start, dur, pid, st in segs[cid]:
                if st == "IDLE":
                    continue
                elif st == "CONTEXT_SWITCH":
                    ax.broken_barh([(start, dur)], (y_pos + 1.5, 7.0), facecolors="#444444", edgecolors="none")
                elif st == "MEM_STALL":
                    ax.broken_barh([(start, dur)], (y_pos + 1.5, 7.0), facecolors="#FFB000", edgecolors="none", hatch="///")
                else:  # RUNNING
                    color = pid_colors.get(pid, COLORS["blue"])
                    ax.broken_barh([(start, dur)], (y_pos + 1.0, 8.0), facecolors=color, edgecolors="white", linewidth=0.35)
                    if dur >= max(35, global_max_cycle * 0.028):
                        ax.text(
                            start + dur / 2.0,
                            y_pos + 5.0,
                            f"P{pid}",
                            ha="center",
                            va="center",
                            fontsize=5.5,
                            color="black",
                            fontweight="bold",
                            bbox={"boxstyle": "round,pad=0.12", "facecolor": "white", "alpha": 0.72, "edgecolor": "none"},
                        )

        ax.set_yticks([cid * 10 + 5 for cid in core_ids])
        ax.set_yticklabels([f"Núcleo {cid}" for cid in core_ids])
        ax.set_ylim(0, len(core_ids) * 10 + 2)
        ax.set_xlim(0, global_max_cycle * 1.02)
        ax.set_title(f"{title}  [Makespan = {max_c} ciclos]", fontsize=8)
        ax.grid(True, axis="x", linestyle="--", alpha=0.35)
        ax.grid(False, axis="y")

    axes[-1].set_xlabel("Tempo de Simulação (ciclos globais)")

    # Legenda compacta dos estados especiais acima dos painéis
    legend_handles = [
        mpatches.Patch(facecolor=pid_colors[1], edgecolor="black", label="RUNNING (cor por PID P1..P16)"),
        mpatches.Patch(facecolor="#FFB000", hatch="///", edgecolor="black", label="MEM_STALL (falta de página / WB)"),
        mpatches.Patch(facecolor="#444444", edgecolor="black", label="CONTEXT_SWITCH (4 ciclos)"),
    ]
    fig.legend(handles=legend_handles, loc="upper center", bbox_to_anchor=(0.5, 1.02), fontsize=7, ncol=3, frameon=True)

    fig.tight_layout(rect=[0, 0, 1, 0.96])
    save_figure(fig, fig_dir, "fig6_gantt_4cores")


def main() -> None:
    parser = argparse.ArgumentParser(description="Gera os 6 graficos IEEE a partir dos CSVs de experimentos.")
    parser.add_argument("--results", type=Path, default=Path("results"), help="Diretorio com os CSVs")
    parser.add_argument("--fig-dir", type=Path, default=Path("results/figures"), help="Diretorio de saida das figuras")
    args = parser.parse_args()

    setup_ieee_style()
    print(f"Gerando figuras IEEE em {args.fig_dir}/...")
    plot_fig1_multicore_vs_baseline(args.results, args.fig_dir)
    plot_fig2_schedulers_comparison(args.results, args.fig_dir)
    plot_fig3_cpu_util_efficiency(args.results, args.fig_dir)
    plot_fig4_quantum_sensitivity(args.results, args.fig_dir)
    plot_fig5_memory_policies_belady(args.results, args.fig_dir)
    plot_fig6_gantt_4cores(args.results, args.fig_dir)
    print("Concluido!")


if __name__ == "__main__":
    main()
