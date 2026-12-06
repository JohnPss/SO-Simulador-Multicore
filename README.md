# Simulador Multicore RISC 16-bits & Gerenciamento de Memória (Modelo Tanenbaum)

Simulador determinístico de **arquitetura multicore SMP** e **memória virtual paginada (Modelo Tanenbaum)** em **C++17**, desenvolvido como Trabalho Final da disciplina de **Sistemas Operacionais Modernos** (DECOM-DV / CEFET-MG).

O projeto estende o simulador single-core RISC 16 bits (*baseline* `BatchManager`) para `n` núcleos compartilhando uma RAM principal unificada, com quatro políticas de escalonamento (não preemptivo e preemptivo), troca de contexto, proteção de memória e substituição de páginas (`FIFO`, `LRU` e `Clock`) com *dirty bit* (*write-back*). Também inclui validação automática (`--self-check`) e scripts para gerar os CSVs e figuras dos experimentos (`make bench`).

---

## 1. Visão Geral da Arquitetura

- **Execução determinística ciclo a ciclo:** um clock global avança de 1 em 1 ciclo percorrendo os núcleos `0..n-1` em ordem fixa, sem threads, garantindo resultados reproduzíveis.
- **Lote Fixo em `t = 0`:** todos os programas são lidos do disco antes do início do loop de simulação (`Kernel::loadBatch()`). A admissão de novos processos durante a execução é estritamente proibida.
- **Arquitetura Multicore SMP (`n` configurável):** suporta `1` a `64` núcleos (padrão `4`; benchmarks em `1, 2, 4, 8`), cada qual com sua própria instância isolada de `CPU` (`RegisterBank` `R0..R7`, `PC`, `IR`, `ULA` e `ControlUnit`), conectados a uma fila global `READY` e a uma única RAM principal compartilhada.
- **Escalonamento (4 Políticas × 2 Modos):**
  - **FCFS** (*First-Come, First-Served*)
  - **SJN / SRTN** (*Shortest Job Next* não preemptivo; *Shortest Remaining Time Next* com quantum no modo preemptivo)
  - **RR** (*Round Robin* circular com quantum configurável)
  - **Prioridade + Aging** (`1` = maior prioridade, `5` = menor prioridade; promoção por *aging* anti-*starvation* no modo preemptivo, desativável via `--no-aging`)
  - **Troca de Contexto Real:** salva/restaura `CPUContext` (`R0..R7`, `PC`, `IR`) e alterna o espaço de tabela de páginas (`PTBR`/`activePid`) com custo configurável (padrão `4` ciclos; carga fria inicial = `0` ciclos).
- **Memória Virtual (Modelo Tanenbaum, `MMU`):**
  - **Palavra de 16 bits** (`uint16_t`) em toda a pilha e **RAM física unificada** de `65.536` palavras (`0x0000..0x01FF` protegida para o SO; até `4.064` quadros de usuário de 16 palavras).
  - **Endereçamento fatiado:** `12 bits` de bloco lógico (`[15:4]`) + `4 bits` de deslocamento interno (`[3:0]`, configurável via `--offset-bits`), com tradução `addrFisico = 512 + frameId * blockSize + offset`.
  - **Proteção e Isolamento:** `PageTable` + `swapImage` por PCB, bloqueio de escrita em `.text` no nível de palavra (`logicalAddr < codeSize`), proteção NX contra *fetch* em `.data` e isolamento estrito da área do SO (`0..511`).
  - **Políticas de Substituição:** **FIFO**, **LRU** e **Clock (Segunda Chance)** com *dirty bit* e *write-back* (`20` ciclos de *swap-in*, `+20` ciclos para página vítima suja). Inclui workload dedicado reproduzindo a **Anomalia de Belady** (`workloads/belady/belady_job.txt`).
- **Métricas Obrigatórias e Logs:** exporta `output.dat`, `summary.csv`, `processes.csv`, `cores.csv` e `timeline.csv` (`--trace`), registrando as 5 métricas exigidas (**AWT**, **ATT**, **Utilização Média da CPU**, **Eficiência por Núcleo** e **Throughput Global**), além de tempo de resposta, IPC global, Índice de Justiça de Jain, trocas de contexto, migrações, *hit rate*, *swap-outs* e *dirty write-backs*.

---

## 2. Pré-requisitos

- **Compilador C++17:** `g++` (GCC 9+ ou compatível com `<filesystem>`)
- **Build:** `make`
- **Benchmarks e Figuras IEEE (`make bench`):** `python3` com `matplotlib` e `numpy`

Exemplo de instalação em sistemas Debian/Ubuntu:

```bash
sudo apt-get update && sudo apt-get install -y g++ make python3 python3-matplotlib python3-numpy
```

---

## 3. Instruções Exatas de Compilação, Execução, Testes e Benchmarks

### 3.1 Compilar o Simulador

```bash
make
```

Compila todos os módulos com `-std=c++17 -Wall -Wextra -Wpedantic -O2` (0 warnings) e gera o executável `./simulador`.

### 3.2 Executar o Simulador

```bash
# Execução multicore padrão (4 cores, RR preemptivo Q=15, LRU, 64 frames, lote principal + self-check)
make run

# Execução no modo legado single-core (baseline original sobre os 3 jobs clássicos)
make run_legacy
```

### 3.3 Executar Todas as 9 Suítes de Testes

```bash
make test
```

Executa em sequência as **6 suítes legadas do baseline** (mantendo compatibilidade com o simulador original) mais as **3 novas suítes do simulador multicore**:

| Alvo `make` | Escopo Validado |
|---|---|
| `make test_registers` | Banco de registradores (`R0..R7`, `PC`, `IR`, `CPUContext`) e tabela de registradores |
| `make test_ula` | Operações aritméticas/lógicas e flags da ULA 16 bits |
| `make test_control_unit` | Ciclo busca-decodificação-execução da Unidade de Controle (modo legado) |
| `make test_cpu` | Integração completa da CPU com jobs do baseline |
| `make test_memoria` | Memória linear do baseline e proteção da área do SO (`0x0000..0x01FF`) |
| `make test_cpu_memoria` | Integração CPU + memória do baseline |
| `make test_mmu` | Fatiamento `12+4` bits, isolamento, proteção `.text`/NX/SO, `FIFO`/`LRU`/`Clock`, `dirty bit` + *write-back* e **Anomalia de Belady** |
| `make test_scheduler` | `FCFS`, `SJN`/`SRTN`, `RR` e `PRIORITY` (+ *aging* ON/OFF e rodízio por quantum) nos 2 modos |
| `make test_multicore` | Conferência exata à mão das 5 métricas e invariantes, proibição de admissão dinâmica, determinismo bit-a-bit, matriz 48 cenários com `--self-check`, pressão severa de memória, *aging* anti-*starvation* e schemas CSV |

### 3.4 Executar Matriz Experimental e Gerar Gráficos IEEE (`make bench`)

```bash
make bench
```

Executa `scripts/run_experiments.py` (baseline single-core + experimentos de escalabilidade `1/2/4/8` cores, comparação *aging* ON/OFF, sensibilidade ao quantum `Q=5..100`, políticas de memória `FIFO`/`LRU`/`Clock` em `8..64` frames, Anomalia de Belady e traces de Gantt) seguido de `scripts/plot_results.py`, produzindo todos os CSVs em `results/` e as **6 figuras padrão IEEE (PNG 300 DPI + PDF vetorial)** em `results/figures/`.

### 3.5 Como os Resultados São Validados

- `--self-check` reexecuta cada job no caminho de dados do baseline original (`CPU::step()` legado + RAM linear) e exige `R0..R7`, `PC`, toda a memória lógica e o nº de instruções idênticos, mesmo com preempção, migração entre núcleos e swap de páginas. Todos os cenários do Exp 1, os traces de Gantt e os cenários de 8/12 quadros do Exp 3 rodam com ele.
- `results/exp0_calibration.csv`: com 1 núcleo e custos de page fault/troca de contexto zerados, o makespan multicore (`3708`) e as instruções (`2926`) são iguais aos ciclos de RAM e instruções do baseline; o `make bench` aborta se divergir.
- `make test` inclui cenários com linha do tempo calculada à mão (RR com troca de contexto; Prioridade + aging) e a Anomalia de Belady na sequência clássica `1,2,3,4,1,2,5,1,2,3,4,5` (FIFO 3→4 quadros: 9→10 faults; LRU: 10→8).
- `scripts/verify/`: simulador de referência independente em Python (`refsim.py`), escrito do zero a partir do modelo de tempo. `python3 scripts/verify/compare.py` (depois do `make`) compara o C++ com ele em 189 cenários (métricas por processo, por núcleo, globais e linha do tempo ciclo a ciclo) e deve terminar com `189 cenarios, 0 falhas`.

### 3.6 Limpeza de Artefatos de Build

```bash
make clean
```

---

## 4. Referência Completa da CLI (`./simulador`)

```text
Uso: ./simulador [opcoes] [job1.txt job2.txt ...]
```

### Opções de Arquitetura e Escalonamento

| Flag | Argumento | Padrão | Descrição |
|---|---|---|---|
| `--cores` | `N` (`1..64`) | `4` | Número de núcleos SMP compartilhando a RAM unificada |
| `--policy` | `fcfs \| sjn \| rr \| priority` | `fcfs` | Política de escalonamento global (aliases: `srtn`, `round-robin`, `prio`) |
| `--mode` | `non-preemptive \| preemptive` | `non-preemptive` | Modo de execução (aliases: `np`, `p`) |
| `--quantum` | `Q` (`>= 1`) | `15` | Fatia de tempo em ciclos `RUNNING` no modo preemptivo |
| `--no-aging` | *(flag)* | *desligada* | Desativa *aging* na política `priority` preemptiva |
| `--aging-interval` | `K` (`>= 1`) | `30` | Ciclos acumulados em `READY` para promover `effectivePriority` em 1 nível |
| `--cs-cost` | `C` (`>= 0`) | `4` | Custo em ciclos de cada troca de contexto subsequente à carga fria |

### Opções de Memória Virtual (Modelo Tanenbaum)

| Flag | Argumento | Padrão | Descrição |
|---|---|---|---|
| `--mem-policy` | `fifo \| lru \| clock` | `lru` | Política global de substituição de páginas (alias: `second-chance`) |
| `--frames` | `M` (`1..4064`) | `64` | Quantidade de quadros físicos no pool compartilhado da RAM |
| `--offset-bits` | `B` (`1..12`) | `4` | Bits de deslocamento interno (`4` → bloco de `16` palavras) |
| `--pf-cost` | `P` (`>= 0`) | `20` | Penalidade em ciclos (`MEM_STALL`) por *page fault* (*swap-in*) |
| `--wb-cost` | `W` (`>= 0`) | `20` | Penalidade adicional em ciclos para *write-back* de página suja (`dirty`) |

### Opções de Entrada, Saída e Validação

| Flag | Argumento | Padrão | Descrição |
|---|---|---|---|
| `--batch` | `<manifesto \| dir>` | *(3 jobs base)* | Manifesto `.list`/`.csv` (`arquivo[,prio[,burst]]`) ou diretório com `.txt` |
| `--out-dir` | `<dir>` | `results/last_run` | Diretório de saída para `output.dat`, `summary.csv`, `processes.csv`, `cores.csv` |
| `--append-summary` | `<csv>` | *(nenhum)* | Anexa a linha de resumo consolidado ao CSV especificado |
| `--trace` | *(flag)* | *desligada* | Exporta `timeline.csv` ciclo a ciclo para geração de Diagramas de Gantt |
| `--self-check` | *(flag)* | *desligada* | Reexecuta cada job no caminho de dados do baseline single-core original (`CPU::step()` legado + RAM linear) e compara `R0..R7`, `PC`, todo o espaço lógico de memória e a contagem de instruções |
| `--legacy` | *(flag)* | *desligada* | Executa o `BatchManager` single-core original do baseline |
| `--quiet` | *(flag)* | *desligada* | Suprime o relatório detalhado no `stdout` |
| `-h`, `--help` | *(flag)* | — | Exibe ajuda completa da linha de comando |

### Exemplos Práticos

```bash
# 1. Round Robin preemptivo em 4 cores com validação funcional (--self-check) e trace Gantt
./simulador --cores 4 --policy rr --mode preemptive --quantum 15 \
  --mem-policy lru --frames 64 --batch workloads/lote_principal/batch.list \
  --out-dir results/last_run --trace --self-check

# 2. Prioridade preemptiva comparando Aging ativo vs --no-aging
./simulador --cores 4 --policy priority --mode preemptive --quantum 15 \
  --aging-interval 30 --batch workloads/lote_principal/batch.list --out-dir results/last_run
./simulador --cores 4 --policy priority --mode preemptive --quantum 15 \
  --no-aging --batch workloads/lote_principal/batch.list --out-dir results/last_run

# 3. Estresse de memória com substituição Clock em 16 frames e self-check
./simulador --cores 4 --policy rr --mode preemptive --quantum 15 \
  --mem-policy clock --frames 16 --batch workloads/lote_principal/batch.list --self-check

# 4. Reproduzir a Anomalia de Belady (FIFO 4 frames = 12 faults vs 5 frames = 13 faults)
./simulador workloads/belady/belady_job.txt --cores 1 --mem-policy fifo --frames 4 --self-check
./simulador workloads/belady/belady_job.txt --cores 1 --mem-policy fifo --frames 5 --self-check

# 5. Executar o baseline single-core original sobre o lote principal
./simulador --legacy --batch workloads/lote_principal/batch.list
```

---

## 5. Formato de Jobs e Metadados Retrocompatíveis

Os arquivos `.txt` mantêm compatibilidade com a ISA RISC de 16 bits do baseline (`LOAD`, `ADD`, `STORE`, `SUB`, `AND`, `OR`, `BEQ`, `JUMP`, `HALT`). Metadados opcionais para `SJN`/`SRTN` e `PRIORITY` são declarados em comentários `//` (ignorados pelo parser legado):

```text
// @priority 2
// @burst 180
1010
1111
...
F000

.data
10 0005
11 0007
```

---

## 6. Estrutura do Repositório

```text
.
├── main.cpp                          # Interface CLI completa (multicore + modo --legacy)
├── Makefile                          # Build, run, run_legacy, 9 suítes de testes e make bench
├── src/
│   ├── defines.hpp                   # ISA RISC 16-bits, constantes padrão e enums canônicos
│   ├── core/
│   │   ├── sim_config.hpp            # Struct de configuração global da simulação
│   │   ├── core.{hpp,cpp}            # Núcleo físico SMP (IDLE/RUNNING/CONTEXT_SWITCH/MEM_STALL)
│   │   └── kernel.{hpp,cpp}          # Orquestrador determinístico lockstep + self-check
│   ├── scheduler/
│   │   ├── pcb.hpp                   # ProcessControlBlock (CPUContext, PageTable, swapImage, métricas)
│   │   └── scheduler.{hpp,cpp}       # IScheduler + FCFS, SJN/SRTN, RR e Priority (+ Aging)
│   ├── memory/
│   │   ├── memory_bus.hpp            # Interface pura IMemoryBus e MemoryAccessResult
│   │   ├── page_table.hpp            # PageTableEntry e PageTable por processo
│   │   ├── replacement_policy.{hpp,cpp} # Políticas FIFO, LRU e Clock (Segunda Chance)
│   │   └── mmu.{hpp,cpp}             # MMU Tanenbaum (12+4 bits, proteção, swap, write-back)
│   ├── metrics/
│   │   ├── metrics_collector.{hpp,cpp} # Cálculo exato das 5 métricas obrigatórias + Jain Fairness
│   │   └── reporter_csv.{hpp,cpp}    # Exportação de output.dat, summary/processes/cores/timeline.csv
│   ├── cpu/                          # CPU modular RISC 16-bits (RegisterBank, ULA, ControlUnit)
│   ├── memory.{hpp,cpp}              # Memória linear do baseline (preservada para --legacy/testes)
│   └── so.{hpp,cpp}                  # Módulo legado preservado
├── loader/                           # JobParser (+ @priority/@burst/manifestos), BatchManager legado
├── tests/                            # 3 jobs do baseline + test_mmu, test_scheduler, test_multicore
├── workloads/
│   ├── lote_principal/               # 16 jobs (4 perfis × 4 jobs), batch.list e expected.json
│   └── belady/belady_job.txt         # Workload executável que reproduz a Anomalia de Belady
├── scripts/
│   ├── gen_workloads.py              # Mini-assembler determinístico gerador dos 16 workloads
│   ├── run_experiments.py            # Orquestrador automatizado da matriz experimental
│   ├── plot_results.py               # Gerador das 6 figuras IEEE (300 DPI PNG + PDF vetorial)
│   └── verify/
│       ├── refsim.py                 # Simulador de referência independente em Python
│       └── compare.py                # Verificação ciclo a ciclo C++ vs. Python (189 cenários)
├── artigo/
│   ├── main.tex                      # Fonte LaTeX do artigo IEEE (IEEEtran)
│   ├── refs.bib                      # Referências bibliográficas (BibTeX)
│   ├── main.pdf                      # PDF compilado do artigo
│   └── figuras/                      # Figuras vetoriais (.pdf) usadas no artigo
├── docs/
│   ├── interfaces.md                 # Contratos de interface, invariantes e schemas CSV
│   ├── notas-artigo.md               # Insumo técnico estruturado, pseudocódigos e tabelas para o artigo IEEE
│   ├── SO_Documentação.pdf           # Documentação do baseline
│   └── SO_ManualAssembly.pdf         # Manual da ISA RISC 16-bits
└── results/
    ├── baseline_singlecore.csv       # Métricas por job no modo --legacy (single-core baseline)
    ├── baseline_summary.csv          # Resumo consolidado do baseline single-core
    ├── exp0_calibration.csv          # 1 core, custos zerados: reproduz exatamente os ciclos de RAM do baseline
    ├── exp1_multicore_sched.csv      # Escalabilidade: 1/2/4/8 cores × 4 políticas × 2 modos (32 cenários, 64 quadros)
    ├── exp1_multicore_sched_nopressure.csv # Mesma matriz sem pressão de memória (4064 quadros)
    ├── exp_aging_comparison.csv      # Prioridade preemptiva: Aging ON vs --no-aging (1/2/4 cores)
    ├── exp2_quantum.csv              # Sensibilidade ao quantum (Q = 5..100) em RR e Prioridade
    ├── exp3_memory.csv               # Memória Tanenbaum: frames 8..64 × FIFO/LRU/Clock (RR e FCFS)
    ├── exp3_belady.csv               # Experimento da Anomalia de Belady (frames 2..7)
    ├── aging/                        # Logs detalhados (processes.csv/cores.csv) do estudo de Aging
    ├── gantt/                        # Traces completos (--trace) de 4 cores para Gantt e eficiência
    └── figures/                      # Figuras IEEE `fig1`..`fig6` em `.png` (300 DPI) e `.pdf`
```
