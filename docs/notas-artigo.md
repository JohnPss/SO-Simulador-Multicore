# Notas Técnicas e Insumos para o Artigo Científico IEEE

Este documento reúne todas as decisões de arquitetura, fluxos detalhados para diagramas vetoriais, pseudocódigos fiéis à implementação, tabela completa de workloads, tabelas numéricas exatas extraídas diretamente dos CSVs em `results/` e pontos de discussão crítica por figura (`fig1..fig6`) para a redação do artigo no **IEEE Conference Template**.

---

## 1. Decisões de Projeto e Justificativas Técnicas

| Decisão | Escolha Adotada | Justificativa Técnica e Fundamentação |
|---|---|---|
| **Motor de Concorrência** | Simulação determinística orientada a ciclos (*lockstep* ciclo a ciclo, `globalCycle = 1, 2, ...`, varrendo núcleos `0..n-1` em ordem fixa) | Garante o *"ambiente de simulação controlado e determinístico"* exigido pelo enunciado. Elimina *race conditions* de escalonamento do SO hospedeiro, assegura reprodutibilidade **100% bit-a-bit** (padrão de simuladores acadêmicos como gem5/Multi2Sim) e permite contabilidade exata ciclo a ciclo. |
| **Topologia Multicore** | SMP simétrico com **fila global única `READY`** e `n` núcleos configuráveis (`1/2/4/8`, padrão `4`) | Garante balanceamento imediato de carga sem distorções por heurísticas de *work stealing* (já que a arquitetura não modela caches L1 privadas). O PCB registra `lastCore` e contabiliza `migrations` para discussão no artigo. |
| **Lote Fixo em `t = 0`** | Todos os processos são carregados via `Kernel::loadBatch()` antes de `Kernel::run()`; chamadas subsequentes são rejeitadas (`simulationStarted_ == true`) | Cumpre literalmente a restrição de proibição de novos processos durante a execução do lote e simplifica a definição analítica de turnaround ($T_i = t_{\text{fim},i} - 0$). |
| **Tratamento de Page Fault** | **Stall contabilizado no núcleo (`MEM_STALL`)** por `20` ciclos (*swap-in*) + `20` ciclos se vítima suja (*dirty write-back*) | Mantém comparação justa 1:1 entre modo **não preemptivo** (onde tarefas executam até `HALT` sem ceder o núcleo) e modo **preemptivo**, além de expor diretamente o impacto de memória na eficiência útil por núcleo. |
| **Troca de Contexto** | Custo explícito configurável (`4` ciclos padrão: 2 de salvamento + 2 de restauração de `CPUContext` + troca de `PTBR`); carga fria inicial = `0` ciclos | Permite evidenciar quantitativamente o *overhead* real da preempção e o trade-off do tamanho do quantum no Round Robin e na Prioridade. Nunca preempta se `READY` estiver vazia. |
| **Fatiamento de Endereços (Tanenbaum)** | Palavras de **16 bits** (`uint16_t`), endereço lógico fatiado em **12 bits de bloco `[15:4]` + 4 bits de deslocamento `[3:0]`** (`blockSize = 16` palavras) | Como `LOAD`/`STORE` na ISA RISC 16 bits do baseline possuem campo de endereço imediato de 8 bits (`0x00..0xFF`), `offsetBits = 4` permite até **16 blocos lógicos distintos (`0..15`)** por processo, exercitando genuinamente localidade temporal, varredura e políticas de substituição (ao contrário de `8+8`, que colapsaria todos os dados no bloco 0). |
| **Proteção `.text` no Nível de Palavra** | `MMU::write()` bloqueia `logicalAddr < pcb->codeSize`; `MMU::read(..., isFetch=true)` bloqueia `logicalAddr >= pcb->codeSize` (NX); área física `[0..511]` reservada ao SO | Jobs compactos do baseline (`job1_soma.txt`, `job2_vetor.txt`, `job3_loop.txt`) colocam `.text` em `0x00..0x08` e `.data` em `0x0A..0x0F` dentro do **mesmo bloco lógico 0**. A checagem em nível de palavra preserva 100% de retrocompatibilidade sem sacrificar proteção contra sobrescrita de código ou execução de dados. |
| **Aging + Quantum em Lote Fixo `t = 0`** | Em `PRIORITY` preemptivo: a cada `agingInterval = 30` ciclos em `READY`, `effectivePriority = max(1, effectivePriority - 1)`; a prioridade promovida é preservada durante o quantum atribuído e restaurada na preempção/fim do quantum | Sem *aging* em um lote fixo admitido em `t=0`, prioridades estáticas nunca sofreriam preempção por chegada tardia, causando *starvation* severo de processos prioridade 5. Com *aging* + rodízio de quantum, ocorrem preempções reais e o tempo de resposta dos processos P5 cai até **10,7×**. |
| **Dirty Bit + Write-Back Realista** | Escritas (`STORE`) marcam `pte.dirty = frame.dirty = true`; ao evictar página suja, copia 16 palavras para `pcb.swapImage` (`+20` ciclos); no encerramento (`releaseProcessFrames`), faz flush para `swapImage` sem somar `swapOuts`/`dirtyWriteBacks` | Garante **100% de integridade funcional** (comprovada via `--self-check` contra referência single-core mesmo com apenas 4–8 frames) e distingue o custo real de páginas limpas vs. modificadas. |

---

## 2. Tabela Comparativa: Baseline Single-Core vs. Simulador Multicore

| Dimensão | Baseline Single-Core (`--legacy`) | Simulador Multicore Atual |
|---|---|---|
| **Processamento** | 1 CPU fixa (`BatchManager` sequencial, 1 job por vez) | `n` núcleos SMP configuráveis (`1..64`; experimentos em `1, 2, 4, 8`) |
| **Execução e Concorrência** | Bare-metal sequencial; CPU ligada diretamente a variáveis globais (`RAM[]`, `clockGlobal`) | Motor determinístico *lockstep* ciclo-a-ciclo (`Kernel` + `Core` + `IMemoryBus`), zero estado global |
| **Escalonamento** | Apenas ordem sequencial de leitura do lote (equivalente a FCFS NP) | 4 políticas (`FCFS`, `SJN/SRTN`, `RR`, `PRIORITY + Aging`) × 2 modos (`NON_PREEMPTIVE`, `PREEMPTIVE`) |
| **Troca de Contexto** | Inexistente (reset completo entre jobs) | Real: salva/restaura `CPUContext` (`R0..R7`, `PC`, `IR`) + troca `PTBR` (`4` ciclos padrão) |
| **Modelo de Memória** | RAM linear `65536 × 16 bits`, carga fixa em `0x0200` (`+ OS_RESERVED_MEM` hardcoded na UC) | MMU Modelo Tanenbaum: endereços lógicos puros fatiados (`12b bloco + 4b offset`), `PageTable` e `swapImage` por PCB, pool compartilhado de `M` frames (`8..4064`) |
| **Proteção de Memória** | Apenas barreira `< 512` na RAM linear | Isolamento inter-processos, área do SO `[0..511]`, proteção `.text` em nível de palavra e NX em *fetch* |
| **Substituição de Páginas** | Inexistente (penalidade fixa de `50` ciclos de disco por job) | `FIFO`, `LRU` e `Clock (Segunda Chance)` com *dirty bit* + *write-back* (`20` + `20` ciclos) |
| **Métricas e Saídas** | `stdout` + `output.dat` básico por job (instruções, acessos RAM/disco, clock) | 5 métricas obrigatórias (AWT, ATT, Utilização, Eficiência/Núcleo, Throughput) + Resposta, IPC, Jain Fairness, Hit Rate, Gantt (`output.dat`, `summary/processes/cores/timeline.csv`) |
| **Validação e Benchmarks** | 6 suítes unitárias/integração do hardware base | 9 suítes (6 legadas + `test_mmu`, `test_scheduler`, `test_multicore`), `--self-check` funcional e `make bench` (6 figuras IEEE 300 DPI) |

---

## 3. Fluxos Textuais para os 3 Fluxogramas Obrigatórios (Seção III)

### Fluxograma 1 — Arquitetura Geral e Loop Determinístico do `Kernel`
1. **Início / Configuração (`main.cpp`):** lê parâmetros CLI (`SimConfig`: `cores`, `policy`, `mode`, `quantum`, `aging`, `cs_cost`, `mem_policy`, `frames`, `pf_cost`, `wb_cost`, `batch`, `trace`, `self_check`). Se `--legacy`, delega ao `BatchManager` original.
2. **Carga do Lote Fixo em `t = 0` (`Kernel::loadBatch`):**
   - `JobParser` lê todos os `.txt` (e diretivas `// @priority`, `// @burst`).
   - Para cada job `pid = 1..P`: instancia `PCB`, preenche `swapImage` (`.text` + `.data`), dimensiona `PageTable`, registra na `MMU` (`registerProcess`), coloca `state = READY` e insere na fila global do `IScheduler` (`enqueue`).
   - Trava `simulationStarted_ = true` (proíbe novas admissões).
3. **Loop Determinístico Lockstep (`while (!allProcessesTerminated())`):**
   - `globalCycle++`
   - **Fase A — Preempção (núcleos `0..n-1`):** se `core.canBePreempted()` e `scheduler.shouldPreempt(currentPcb)` → `core.preemptProcess()` (salva `CPUContext`, restaura `effectivePriority = priority`, `state = READY`) → `scheduler.enqueue(preempted)`.
   - **Fase B — Despacho (núcleos `0..n-1`):** se `core.isIdle()` e `scheduler.hasReady()` → `next = scheduler.dequeue()` → `core.assignProcess(next, quantum, csCost, globalCycle)`.
   - **Fase C — Avanço de 1 Ciclo (núcleos `0..n-1`):** `core.tick(*mmu_, globalCycle)` (executa `IDLE`, `CONTEXT_SWITCH`, `MEM_STALL` ou `RUNNING` via `CPU::step(*mmu_, pid, globalCycle)`). Se `traceEnabled`, grava `TimelineEvent(cycle, coreId, pid, tickState)`.
   - **Fase D — Espera e Aging:** para cada PCB em `READY`, `waitingCycles++`; invoca `scheduler.onTickWaiting(globalCycle)`.
   - **Fase E — Recolha de Finalizados (núcleos `0..n-1`):** se `core.hasProcessFinished()` (ou estouro de `maxCyclesPerJob`) → `core.releaseFinishedProcess(globalCycle)` (`state = TERMINATED`, `completionCycle = globalCycle`) → `mmu.releaseProcessFrames(pid, writeBackDirty=true)`.
4. **Consolidação e Saída:** `MetricsCollector` calcula métricas por processo, por núcleo e globais; se `--self-check`, executa referência single-core (`1 core, FCFS NP, frames=max, pf=0, cs=0`) e compara `R0..R7`, `PC` e todas as variáveis `.data`; `ReporterCSV` grava `output.dat` e os CSVs.

### Fluxograma 2 — Máquina de Estados do `PCB`/`Core`, `Scheduler` e Troca de Contexto
1. **Estados do PCB:** `NEW` (leitura do disco) → `READY` (admitido em `t=0`, aguarda na fila global SMP) ↔ `RUNNING` (despachado para um `Core`, contabilizando `ctxSwitchCycles`, `memStallCycles` e `cpuBusyCycles`) → `TERMINATED` (`OP_HALT` ou erro fatal de proteção/opcode).
2. **Estados do `Core` em cada ciclo (invariante `makespan = busy + idle + cs + stall`):**
   - **`IDLE`:** sem `currentPcb` nem `pendingPcb` → `idleCycles++`. Ao receber `assignProcess(pcb, Q, csCost)`:
     - Se `!hasRunBefore_` (1ª carga fria) ou `csCost == 0`: chama `loadContextToCPU()` diretamente (`state = RUNNING`, `cs = 0`).
     - Caso contrário: incrementa `contextSwitches++` (core e PCB), define `pendingPcb = pcb`, `csCyclesRemaining = csCost`, entra em **`CONTEXT_SWITCH`**.
   - **`CONTEXT_SWITCH`:** `core.ctxSwitchCycles++`, `pendingPcb.ctxSwitchCycles++`, `csCyclesRemaining--`. Quando zera, chama `loadContextToCPU()` (verifica `lastCore != coreId` para `migrations++`, chama `regBank.setContext(pcb.context)`, zera `waitingSinceAging`, seta `quantumRemaining = Q`, muda para **`RUNNING`**).
   - **`RUNNING`:**
     - Se `firstRunCycle < 0`, grava `firstRunCycle = currentCycle - 1`.
     - Em fronteira limpa (`execCyclesRemaining == 0 && stallCyclesRemaining == 0`): executa `sr = cpu.step(memBus, pid, currentCycle)`.
       - Se `sr.stallCycles > 0`: este ciclo é contabilizado como 1º ciclo de **`MEM_STALL`** (`memStallCycles++`), `stallCyclesRemaining = sr.stallCycles - 1`, `execCyclesRemaining = sr.busyCycles`.
       - Se `sr.stallCycles == 0`: consome 1 ciclo `RUNNING` (`busyCycles++`, atualiza `remainingBurst = max(1, est - busy)`, decrementa `quantumRemaining`; se zerar quantum, reseta `effectivePriority = priority`), define `execCyclesRemaining = sr.busyCycles - 1` (`0` para ALU/JUMP/BEQ/HALT; `1` restante para LOAD/STORE).
     - Em continuação de instrução multi-ciclo: consome 1 ciclo `RUNNING` e decrementa `execCyclesRemaining`. Ao zerar, finaliza instrução (`instructionsExecuted++`, salva `context`, aplica `halted`/`kernelError`).
   - **`MEM_STALL`:** `core.memStallCycles++`, `currentPcb.memStallCycles++`, `stallCyclesRemaining--`. (`quantumRemaining` **NÃO** é decrementado durante `MEM_STALL`.) Ao zerar, transita para **`RUNNING`** para concluir os `execCyclesRemaining` da instrução.
3. **Preempção (na fronteira limpa `canBePreempted()`):** `preemptProcess()` salva `regBank.getContext()` no PCB, grava `lastCore = coreId`, restaura `effectivePriority = priority`, zera `waitingSinceAging`, marca `state = READY` e retorna o núcleo a `IDLE` para imediato re-despacho no mesmo ciclo.

### Fluxograma 3 — Tradução de Endereços na `MMU` (Modelo Tanenbaum)
1. **Entrada:** `(pid, logicalAddr, op ∈ {FETCH, LOAD, STORE}, currentCycle)`.
2. **Validações de Proteção:**
   - `pid` registrado? Se não → `protectionError = true`.
   - `logicalAddr < pcb.logicalMemSize`? Se não → `protectionError = true`.
   - Se `op == FETCH` e `logicalAddr >= pcb.codeSize` → violação NX (`protectionError = true`).
   - Se `op == STORE` e `logicalAddr < pcb.codeSize` → violação escrita em `.text` em nível de palavra (`protectionError = true`).
3. **Fatiamento de Bits (16 bits → `12 + 4`):**
   - `block = logicalAddr >> offsetBits` (`>> 4`)
   - `offset = logicalAddr & offsetMask` (`& 0x000F`)
   - Consulta `pte = pcb.pageTable.getEntry(block)`.
4. **Decisão Hit vs. Fault:**
   - **Page Hit (`pte.present == true`):**
     - `physAddr = 512 + pte.frameId * 16 + offset` (verifica `!isAddressInOSArea(physAddr)`).
     - Se leitura: lê `ram[physAddr]`. Se escrita: grava `ram[physAddr] = value` e marca `pte.dirty = frame.dirty = true`.
     - Marca `referenced = true`, `lastAccessCycle = currentCycle`, notifica `replacementPolicy.onPageAccess(frameId, currentCycle)`.
     - Incrementa `pageHits` (MMU e PCB); retorna `{cycles = 1, stallCycles = 0, pageFault = false}`.
   - **Page Fault (`pte.present == false`):**
     - Procura quadro livre (`findFreeFrame()`).
     - Se pool cheio (`frameId == -1`):
       - `frameId = replacementPolicy.selectVictim(frames, currentCycle)` (`FIFO`: frente de `loadQueue_`; `LRU`: menor carimbo monotônico `accessOrder_`; `CLOCK`: varredura circular com `clockHand_` limpando bits `referenced == true` até achar `referenced == false`, sincronizando PTEs).
       - `evictFrame(frameId)`: se `frame.dirty == true`, copia as 16 palavras da RAM física para `ownerPcb.swapImage`, incrementa `dirtyWriteBacks` (MMU e dono), marca `dirtyWB = true`; invalida PTE do dono, incrementa `swapOuts` e chama `onFrameReleased(frameId)`.
     - `loadPageFromSwap(pcb, block, frameId, currentCycle)`: copia 16 palavras de `pcb.swapImage` para `ram[512 + frameId*16 .. +15]`, atualiza `FrameInfo` e `PageTableEntry` (`present = true, referenced = true, dirty = false`), notifica `replacementPolicy.onPageLoad(frameId, currentCycle)`.
     - Efetua leitura ou escrita na palavra em `physAddr` (se `STORE`, marca `dirty = true`).
     - Incrementa `pageFaults` (MMU e PCB); retorna `{cycles = 1, stallCycles = pfCost + (dirtyWB ? wbCost : 0), pageFault = true, dirtyWriteBack = dirtyWB}`.

---

## 4. Pseudocódigos dos 4 Escalonadores (Fiéis a `src/scheduler/scheduler.cpp`)

### Algoritmo 1 — FCFS (`FCFSScheduler`)
```text
Estrutura: fila FIFO ReadyQueue
Parâmetros: mode ∈ {NON_PREEMPTIVE, PREEMPTIVE}, quantum Q

Procedimento Enqueue(pcb):
    ReadyQueue.push_back(pcb)

Função Dequeue() -> PCB:
    se ReadyQueue está vazia então retorna NULO
    retorna ReadyQueue.pop_front()

Função ShouldPreempt(running) -> bool:
    se mode == NON_PREEMPTIVE ou running == NULO ou ReadyQueue está vazia então
        retorna FALSO
    retorna (running.quantumRemaining == 0)
```

### Algoritmo 2 — SJN / SRTN com Quantum (`SJNScheduler`)
```text
Estrutura: lista ReadyList
Parâmetros: mode ∈ {NON_PREEMPTIVE, PREEMPTIVE}, quantum Q

Procedimento Enqueue(pcb):
    ReadyList.push_back(pcb)

Função Metric(p) -> uint32:
    se mode == PREEMPTIVE então retorna p.remainingBurst
    senão retorna p.estimatedBurst

Função Dequeue() -> PCB:
    se ReadyList está vazia então retorna NULO
    best <- ReadyList[0]
    para cada p em ReadyList[1..k-1] faça:
        se Metric(p) < Metric(best) ou (Metric(p) == Metric(best) e p.pid < best.pid) então
            best <- p
    remove best de ReadyList
    retorna best

Função ShouldPreempt(running) -> bool:
    se mode == NON_PREEMPTIVE ou running == NULO ou ReadyList está vazia então
        retorna FALSO
    bestReady <- processo em ReadyList com menor (remainingBurst, pid)
    se bestReady.remainingBurst < running.remainingBurst então
        retorna VERDADEIRO   // Preempção imediata SRTN
    se running.quantumRemaining == 0 e bestReady.remainingBurst == running.remainingBurst
       e bestReady.pid < running.pid então
        retorna VERDADEIRO   // Desempate determinístico ao fim do quantum
    retorna FALSO
```

### Algoritmo 3 — Round Robin (`RRScheduler`)
```text
Estrutura: fila circular FIFO ReadyQueue
Parâmetros: mode ∈ {NON_PREEMPTIVE, PREEMPTIVE}, quantum Q

Procedimento Enqueue(pcb):
    ReadyQueue.push_back(pcb)

Função Dequeue() -> PCB:
    se ReadyQueue está vazia então retorna NULO
    retorna ReadyQueue.pop_front()

Função ShouldPreempt(running) -> bool:
    se mode == NON_PREEMPTIVE ou running == NULO ou ReadyQueue está vazia então
        retorna FALSO
    retorna (running.quantumRemaining == 0)
```

### Algoritmo 4 — Prioridade Preemptiva com Aging (`PriorityScheduler`)
```text
Estrutura: lista ReadyList (ordem de inserção preserva desempate FIFO)
Parâmetros: mode ∈ {NON_PREEMPTIVE, PREEMPTIVE}, quantum Q,
            agingEnabled ∈ {TRUE, FALSE}, agingInterval K, MIN_PRIORITY = 1

Procedimento Enqueue(pcb):
    ReadyList.push_back(pcb)

Função Dequeue() -> PCB:
    se ReadyList está vazia então retorna NULO
    best <- ReadyList[0]
    para cada p em ReadyList[1..k-1] faça:
        se p.effectivePriority < best.effectivePriority então   // estrito: mantém FIFO
            best <- p
    remove best de ReadyList
    retorna best

Função ShouldPreempt(running) -> bool:
    se mode == NON_PREEMPTIVE ou running == NULO ou ReadyList está vazia então
        retorna FALSO
    bestPriority <- min { p.effectivePriority | p ∈ ReadyList }
    se bestPriority < running.effectivePriority então
        retorna VERDADEIRO   // Preempção imediata por maior prioridade (incl. aging)
    se running.quantumRemaining == 0 e bestPriority <= running.effectivePriority então
        retorna VERDADEIRO   // Rodízio por quantum entre processos de mesma prioridade
    retorna FALSO

Procedimento OnTickWaiting(currentCycle):
    se mode != PREEMPTIVE ou não agingEnabled ou K == 0 então retorna
    para cada p em ReadyList faça:
        p.waitingSinceAging <- p.waitingSinceAging + 1
        se p.waitingSinceAging >= K então
            p.waitingSinceAging <- 0
            p.effectivePriority <- max(MIN_PRIORITY, p.effectivePriority - 1)
```

---

## 5. Tabela dos Workloads (16 Jobs do Lote Principal + Job Belady)

Ordem exata de admissão em `t = 0` (`workloads/lote_principal/batch.list` — longos CPU-bound primeiro para evidenciar efeito comboio no FCFS vs. SJN):

| PID | Arquivo | Perfil | Pri. | Burst Decl. | Busy Real (ciclos) | Inst. Exec. | `.text` (pal.) | Páginas Tocadas | Baseline Clock (1-core) |
|---:|---|---|---:|---:|---:|---:|---:|---:|---:|
| 1 | `job08_long_cpu_ultra.txt` | Longo CPU-bound | 4 | 423 | 423 | 416 | 16 | 2 | 473 |
| 2 | `job05_long_cpu_heavy.txt` | Longo CPU-bound | 5 | 402 | 402 | 395 | 16 | 2 | 452 |
| 3 | `job06_long_cpu_srtn.txt` | Longo CPU-bound* | 2 | 180* | 353 | 346 | 16 | 2 | 403 |
| 4 | `job07_long_cpu_bitmix.txt` | Longo CPU-bound | 3 | 283 | 283 | 276 | 16 | 2 | 333 |
| 5 | `job16_mem_stream_heavy.txt` | Mem. Varredura | 5 | 328 | 328 | 223 | 50 | 14 | 378 |
| 6 | `job13_mem_stream_8p.txt` | Mem. Varredura | 1 | 217 | 217 | 148 | 42 | 11 | 267 |
| 7 | `job01_short_arith.txt` | Curto CPU-bound | 1 | 32 | 32 | 25 | 14 | 2 | 82 |
| 8 | `job02_short_logic.txt` | Curto CPU-bound | 2 | 41 | 41 | 34 | 15 | 2 | 91 |
| 9 | `job03_short_diff.txt` | Curto CPU-bound | 3 | 47 | 47 | 40 | 15 | 2 | 97 |
| 10 | `job04_short_accum.txt` | Curto CPU-bound | 4 | 47 | 47 | 40 | 15 | 2 | 97 |
| 11 | `job09_mem_local_a.txt` | Mem. Localidade | 1 | 253 | 253 | 158 | 32 | 8 | 303 |
| 12 | `job10_mem_local_b.txt` | Mem. Localidade | 2 | 293 | 293 | 183 | 32 | 8 | 343 |
| 13 | `job11_mem_local_c.txt` | Mem. Localidade | 3 | 213 | 213 | 133 | 32 | 8 | 263 |
| 14 | `job12_mem_local_d.txt` | Mem. Localidade | 5 | 333 | 333 | 208 | 32 | 8 | 383 |
| 15 | `job14_mem_stream_9p.txt` | Mem. Varredura | 2 | 241 | 241 | 164 | 46 | 12 | 291 |
| 16 | `job15_mem_stream_10p.txt` | Mem. Varredura | 4 | 202 | 202 | 137 | 50 | 14 | 252 |
| **Total** | **16 processos** | **4 perfis × 4 jobs** | **1..5** | **3.535** | **3.708** | **2.926** | **451** | **99** | **4.508** |

\* `job06_long_cpu_srtn.txt` declara intencionalmente `@burst 180` frente ao burst real de `353` ciclos para testar erro de estimativa de burst no SJN/SRTN.

- **Workload de Belady (`workloads/belady/belady_job.txt`):** 15 instruções (`codeSize = 15`, bloco lógico 0) executando a sequência clássica de Belady (`1, 2, 3, 4, 1, 2, 5, 1, 2, 3, 4, 5`) via `LOAD` nos blocos `1..5` (`0x10..0x50`) + soma checksum `R5 = 1 + 5 = 6` gravada em `[0x51]` (`STORE` no bloco 5) + `HALT`. Total: `15` instruções, `28` acessos de memória (`28` ciclos `busy`), `6` páginas lógicas distintas (`0..5`).

---

## 6. Tabelas Numéricas Exatas (Extraídas Diretamente de `results/`)

### Tabela 1 — Baseline Single-Core vs. Simulador Multicore (`1, 2, 4, 8` cores × 4 políticas × 2 modos; `frames=64, LRU, Q=15, cs=4, pf=20, wb=20`)

**Referência — Baseline Single-Core Original (`results/baseline_summary.csv`, `./simulador --legacy`):**
- `Makespan = 4.508 ciclos` (`3.708` acessos RAM + `16 × 50 = 800` ciclos de disco) | `Instruções = 2.926`
- `AWT = 2.309,1250` ciclos | `ATT = 2.590,8750` ciclos | `Throughput = 3,5492 proc/1000c` | `IPC = 0,6491`

| Núcleos | Política | Modo | Makespan (ciclos) | Speedup $S(n)=T_1/T_n$ | Speedup vs. Baseline | Ef. Paralela $S(n)/n$ (%) | Throughput (proc/1000c) | Utilização CPU (%) | Eficiência Útil (%) |
|---:|---|---|---:|---:|---:|---:|---:|---:|---:|
| 1 | FCFS | NP | 5.748 | 1,00× | 0,78× | 100,0% | 2,7836 | 100,00% | 64,51% |
| 1 | FCFS | Preempt. | 12.780 | 1,00× | 0,35× | 100,0% | 1,2520 | 100,00% | 29,01% |
| 1 | SJN | NP | 5.748 | 1,00× | 0,78× | 100,0% | 2,7836 | 100,00% | 64,51% |
| 1 | SJN | Preempt. | 5.748 | 1,00× | 0,78× | 100,0% | 2,7836 | 100,00% | 64,51% |
| 1 | RR | NP | 5.748 | 1,00× | 0,78× | 100,0% | 2,7836 | 100,00% | 64,51% |
| 1 | RR | Preempt. | 12.780 | 1,00× | 0,35× | 100,0% | 1,2520 | 100,00% | 29,01% |
| 1 | PRIORITY | NP | 5.748 | 1,00× | 0,78× | 100,0% | 2,7836 | 100,00% | 64,51% |
| 1 | PRIORITY | Preempt. | 12.804 | 1,00× | 0,35× | 100,0% | 1,2496 | 100,00% | 28,96% |
| 2 | FCFS | NP | 2.972 | 1,93× | 1,52× | 96,7% | 5,3836 | 96,64% | 62,38% |
| 2 | FCFS | Preempt. | 6.232 | 2,05× | 0,72× | 102,5% | 2,5674 | 99,84% | 29,75% |
| 2 | SJN | NP | 2.937 | 1,96× | 1,53× | 97,9% | 5,4477 | 97,79% | 63,13% |
| 2 | SJN | Preempt. | 2.937 | 1,96× | 1,53× | 97,9% | 5,4477 | 97,79% | 63,13% |
| 2 | RR | NP | 2.972 | 1,93× | 1,52× | 96,7% | 5,3836 | 96,64% | 62,38% |
| 2 | RR | Preempt. | 6.232 | 2,05× | 0,72× | 102,5% | 2,5674 | 99,84% | 29,75% |
| 2 | PRIORITY | NP | 2.924 | 1,97× | 1,54× | 98,3% | 5,4720 | 98,22% | 63,41% |
| 2 | PRIORITY | Preempt. | 6.308 | 2,03× | 0,71× | 101,5% | 2,5365 | 99,65% | 29,39% |
| 4 | FCFS | NP | 1.582 | 3,63× | 2,85× | 90,8% | 10,1138 | 90,64% | 58,60% |
| 4 | FCFS | Preempt. | 2.841 | 4,50× | 1,59× | 112,5% | 5,6318 | 98,20% | 32,63% |
| 4 | SJN | NP | 1.491 | 3,86× | 3,02× | 96,4% | 10,7311 | 96,18% | 62,17% |
| 4 | SJN | Preempt. | 1.491 | 3,86× | 3,02× | 96,4% | 10,7311 | 96,18% | 62,17% |
| 4 | RR | NP | 1.582 | 3,63× | 2,85× | 90,8% | 10,1138 | 90,64% | 58,60% |
| 4 | RR | Preempt. | 2.841 | 4,50× | 1,59× | 112,5% | 5,6318 | 98,20% | 32,63% |
| 4 | PRIORITY | NP | 1.578 | 3,64× | 2,86× | 91,1% | 10,1394 | 90,87% | 58,75% |
| 4 | PRIORITY | Preempt. | 2.455 | 5,22× | 1,84× | 130,4% | 6,5173 | 97,80% | 37,76% |
| 8 | FCFS | NP | 928 | 6,19× | 4,86× | 77,4% | 17,2414 | 77,05% | 49,95% |
| 8 | FCFS | Preempt. | 1.143 | 11,18× | 3,94× | 139,8% | 13,9983 | 88,28% | 40,55% |
| 8 | SJN | NP | 985 | 5,84× | 4,58× | 72,9% | 16,2437 | 72,84% | 47,06% |
| 8 | SJN | Preempt. | 985 | 5,84× | 4,58× | 72,9% | 16,2437 | 72,84% | 47,06% |
| 8 | RR | NP | 928 | 6,19× | 4,86× | 77,4% | 17,2414 | 77,05% | 49,95% |
| 8 | RR | Preempt. | 1.143 | 11,18× | 3,94× | 139,8% | 13,9983 | 88,28% | 40,55% |
| 8 | PRIORITY | NP | 1.026 | 5,60× | 4,39× | 70,0% | 15,5945 | 69,69% | 45,18% |
| 8 | PRIORITY | Preempt. | 953 | 13,44× | 4,73× | 167,9% | 16,7891 | 84,16% | 48,64% |

*(Fração paralela empírica de Amdahl ajustada para FCFS NP em $n=8$: $p = 0,9583$, fração serial efetiva $1 - p = 4,17\%$.)*

---

### Tabela 2 — Comparação dos 4 Escalonadores em 4 Núcleos (Não Preemptivo vs. Preemptivo, `frames=64, LRU, Q=15`)

| Política | Modo | Makespan | AWT (ciclos) | ATT (ciclos) | Tempo Resposta (ciclos) | Jain Fairness | Context Switches | Migrações | Page Faults | Swap-Outs |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **FCFS** | Não Preemptivo | 1.582 | 489,1250 | 847,6250 | 492,1250 | 0,5488 | 12 | 0 | 99 | 0 |
| **FCFS** | Preemptivo (`Q=15`) | 2.841 | 1.432,3750 | 2.129,8750 | 93,7500 | 0,9378 | 238 | 171 | 241 | 143 |
| **SJN** | Não Preemptivo | **1.491** | **379,3125** | **737,8125** | 382,3125 | 0,8843 | 12 | 0 | 99 | 0 |
| **SJN / SRTN** | Preemptivo (`Q=15`) | **1.491** | **379,3125** | **737,8125** | 382,3125 | 0,8843 | 12 | 0 | 99 | 0 |
| **Round Robin** | Não Preemptivo ($Q\to\infty$) | 1.582 | 489,1250 | 847,6250 | 492,1250 | 0,5488 | 12 | 0 | 99 | 0 |
| **Round Robin** | Preemptivo (`Q=15`) | 2.841 | 1.432,3750 | 2.129,8750 | **93,7500** | **0,9378** | 238 | 171 | 241 | 143 |
| **Prioridade** | Não Preemptivo | 1.578 | 440,5625 | 799,0625 | 443,5625 | 0,7365 | 12 | 0 | 99 | 0 |
| **Prioridade** | Preemptivo (`Q=15`, Aging) | 2.455 | 1.155,9375 | 1.756,1875 | 99,1250 | 0,9326 | 204 | 156 | 196 | 97 |

> **Nota conceitual importante (SJN vs. SRTN em lote fixo `t=0`):** Como todos os 16 processos chegam em `t=0`, o despacho inicial já ordena por `estimatedBurst` crescente. Durante a execução, `remainingBurst = max(1, estimatedBurst - cpuBusyCycles)` decresce monotonicamente, permanecendo sempre $\le$ ao `remainingBurst` de qualquer processo ainda em `READY` — inclusive para `job06_long_cpu_srtn` (cujo burst estimado `180` satura em `1` após 180 ciclos). Por isso, em lote fixo `t=0`, SRTN coincide com SJN NP; a capacidade preemptiva real do SRTN é comprovada unitariamente em `tests/test_scheduler.cpp` (`testSJNPreemptiveSRTN`). Analogamente, `FCFS Preemptivo` com quantum `Q=15` converge estruturalmente para `Round Robin (Q=15)`.

---

### Tabela 3 — Estudo de Aging: Prioridade Preemptiva (`Aging ON` vs. `--no-aging`, `Q=15, agingInterval=30, frames=64, LRU`)

| Núcleos | Aging | Makespan | AWT Global | ATT Global | Resposta Global | Resposta Média P5 (Máx. P5) | Resposta Média P1 | Jain Fairness | Context Switches | Page Faults (Swap-Outs) |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | **ON** (`K=30`) | 12.804 | 8.881,0000 | 9.681,2500 | **479,1250** | **454,3 (889)** | 316,0 | **0,9464** | 259 | 297 (205) |
| 1 | **OFF** (`--no-aging`) | 6.604 | 3.042,1250 | 3.454,8750 | 2.416,8125 | 4.848,3 (4.908) | 59,7 | 0,6420 | 229 | 99 (0) |
| 2 | **ON** (`K=30`) | 6.308 | 3.956,1875 | 4.741,9375 | **222,1875** | **250,3 (396)** | 98,3 | **0,9531** | 251 | 285 (193) |
| 2 | **OFF** (`--no-aging`) | 3.163 | 1.252,8750 | 1.647,3750 | 1.123,6875 | 2.263,3 (2.293) | 19,7 | 0,6366 | 156 | 99 (0) |
| 4 | **ON** (`K=30`) | 2.455 | 1.155,9375 | 1.756,1875 | **99,1250** | **177,7 (217)** | **0,0** | **0,9326** | 204 | 196 (97) |
| 4 | **OFF** (`--no-aging`) | 1.611 | 484,9375 | 852,9375 | 418,6250 | 945,3 (974) | **0,0** | 0,7829 | 50 | 99 (0) |

---

### Tabela 4 — Sensibilidade ao Quantum (`Q = 5, 10, 15, 25, 50, 100`, 4 Núcleos, `frames=64, LRU, cs=4`)

| Política | Quantum $Q$ | Makespan | AWT (ciclos) | ATT (ciclos) | Resposta (ciclos) | Context Switches | Eficiência Útil (%) | Page Faults | Dirty WB | Jain Fairness |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **RR** | 5 | 3.593 | 1.803,8125 | 2.694,3125 | **73,5000** | 690 | 25,80% | 288 | 101 | 0,9541 |
| **RR** | 10 | 3.065 | 1.532,5000 | 2.292,5000 | 87,1250 | 358 | 30,24% | 258 | 93 | 0,9574 |
| **RR** | 15 | 2.841 | 1.432,3750 | 2.129,8750 | 93,7500 | 238 | 32,63% | 241 | 84 | 0,9378 |
| **RR** | 25 | 2.906 | 1.452,1250 | 2.170,8750 | 128,5000 | 148 | 31,90% | 266 | 94 | **0,9593** |
| **RR** | 50 | 3.175 | 1.538,2500 | 2.327,7500 | 181,9375 | 76 | 29,20% | 311 | 120 | 0,8652 |
| **RR** | 100 | **2.514** | **1.218,0000** | **1.834,0000** | 238,1875 | **42** | **36,87%** | **227** | **72** | 0,9542 |
| **Prioridade** | 5 | **1.823** | **750,8750** | **1.191,8750** | **76,6875** | 327 | **50,85%** | **101** | **1** | 0,8397 |
| **Prioridade** | 10 | 2.038 | 901,0625 | 1.397,5625 | 92,8125 | 249 | 45,49% | 137 | 25 | 0,9053 |
| **Prioridade** | 15 | 2.455 | 1.155,9375 | 1.756,1875 | 99,1250 | 204 | 37,76% | 196 | 58 | 0,9326 |
| **Prioridade** | 25 | 2.887 | 1.412,4375 | 2.121,9375 | 132,3125 | 141 | 32,11% | 262 | 92 | **0,9610** |
| **Prioridade** | 50 | 3.005 | 1.406,1250 | 2.153,1250 | 186,9375 | 76 | 30,85% | 292 | 105 | 0,6973 |
| **Prioridade** | 100 | 2.339 | 1.105,6250 | 1.685,6250 | 234,0000 | **43** | 39,63% | 209 | 61 | 0,7755 |

---

### Tabela 5 — Memória Tanenbaum (`frames = 8..64`, `FIFO` vs. `LRU` vs. `Clock`, 4 Núcleos)

#### 5A — Round Robin Preemptivo (`Q = 15`, alta concorrência de working sets)

| Quadros ($M$) | FIFO Faults (Hit%) | LRU Faults (Hit%) | Clock Faults (Hit%) | FIFO Swap / WB | LRU Swap / WB | Clock Swap / WB | Makespan (FIFO / LRU / Clock) |
|---:|---:|---:|---:|---:|---:|---:|---:|
| **8** | 1.208 (67,42%) | **1.145 (69,12%)** | 1.189 (67,93%) | 1.173 / 228 | 1.109 / 225 | 1.151 / 225 | 8.645 / **8.236** / 8.472 |
| **12** | 984 (73,46%) | **887 (76,08%)** | 910 (75,46%) | 942 / 223 | 843 / 223 | 865 / 223 | 7.348 / **6.880** / 7.024 |
| **16** | 863 (76,73%) | 837 (77,43%) | **810 (78,16%)** | 817 / 219 | 792 / 220 | 757 / 214 | 6.655 / 6.535 / **6.469** |
| **24** | 775 (79,10%) | 770 (79,23%) | **760 (79,50%)** | 714 / 209 | 707 / 205 | 700 / 208 | 6.188 / 6.179 / **6.151** |
| **32** | 672 (81,88%) | **665 (82,07%)** | 680 (81,66%) | 603 / 189 | 597 / 191 | 617 / 197 | **5.521** / 5.523 / 5.639 |
| **48** | 456 (87,70%) | **347 (90,64%)** | 392 (89,43%) | 376 / 173 | 261 / 119 | 307 / 156 | 4.321 / **3.567** / 3.943 |
| **64** | 343 (90,75%) | **241 (93,50%)** | 259 (93,02%) | 253 / 136 | 143 / 84 | 160 / 86 | 3.575 / **2.841** / 2.917 |

*(Destaque: em $M=64$ quadros, **LRU reduz em 29,7%** os page faults frente ao FIFO — `241` vs. `343` — e **Clock reduz em 24,5%** — `259` vs. `343`, capturando 82,4% do ganho do LRU com custo $O(1)$ de 1 bit de referência!)*

#### 5B — FCFS Não Preemptivo (no máximo 4 working sets simultâneos)

| Quadros ($M$) | FIFO Faults (Hit%) | LRU Faults (Hit%) | Clock Faults (Hit%) | FIFO Swap / WB | LRU Swap / WB | Clock Swap / WB | Makespan (FIFO / LRU / Clock) |
|---:|---:|---:|---:|---:|---:|---:|---:|
| **8** | 963 (74,03%) | **840 (77,35%)** | 890 (76,00%) | 923 / 218 | 799 / 217 | 851 / 214 | 7.452 / **6.752** / 7.032 |
| **12** | 722 (80,53%) | **608 (83,60%)** | 641 (82,71%) | 676 / 215 | 561 / 212 | 595 / 214 | 6.052 / **5.392** / 5.632 |
| **16** | 619 (83,31%) | **506 (86,35%)** | 517 (86,06%) | 565 / 213 | 444 / 192 | 462 / 209 | 5.452 / **4.722** / 4.852 |
| **24** | 432 (88,35%) | 257 (93,07%) | **242 (93,47%)** | 356 / 190 | 171 / 93 | 156 / 108 | 4.380 / **3.019** / 3.020 |
| **32** | 179 (95,17%) | 159 (95,71%) | **157 (95,77%)** | 85 / 49 | 60 / 48 | 60 / 43 | 2.321 / 2.197 / **2.177** |
| **48** | 99 (97,33%) | 99 (97,33%) | 99 (97,33%) | 0 / 0 | 0 / 0 | 0 / 0 | 1.582 / 1.582 / 1.582 |
| **64** | 99 (97,33%) | 99 (97,33%) | 99 (97,33%) | 0 / 0 | 0 / 0 | 0 / 0 | 1.582 / 1.582 / 1.582 |

*(Em $M=24$ quadros sob FCFS NP, LRU e Clock reduzem os page faults em **40,5% e 44,0%** frente ao FIFO — `257`/`242` vs. `432` — e reduzem o makespan em **31,1%**. A partir de $M \ge 48$, todos os 4 processos simultâneos cabem integralmente na RAM, restando apenas os `99` compulsory faults.)*

---

### Tabela 6 — Reprodução da Anomalia de Belady (`workloads/belady/belady_job.txt`, 1 núcleo, `28` acessos de memória)

| Quadros ($M$) | FIFO Faults (Hit%) | FIFO Makespan | LRU Faults (Hit%) | LRU Makespan | Clock Faults (Hit%) | Clock Makespan | Observação |
|---:|---:|---:|---:|---:|---:|---:|---|
| **2** | 19 (32,14%) | 408 | 13 (53,57%) | 288 | 19 (32,14%) | 408 | Thrashing severo |
| **3** | 17 (39,29%) | 368 | 13 (53,57%) | 288 | 14 (50,00%) | 308 | Bloco 0 (`.text`) compete com dados |
| **4** | **12 (57,14%)** | **268** | **11 (60,71%)** | **248** | **12 (57,14%)** | **268** | Ponto pré-anomalia |
| **5** | **13 (53,57%) ↑** | **288 ↑** | **9 (67,86%) ↓** | **208 ↓** | **12 (57,14%) =** | **268 =** | **ANOMALIA DE BELADY no FIFO (`12 → 13`, +20 ciclos)!** |
| **6** | 6 (78,57%) | 148 | 6 (78,57%) | 148 | 6 (78,57%) | 148 | Todos os 6 blocos (`0..5`) cabem na RAM |
| **7** | 6 (78,57%) | 148 | 6 (78,57%) | 148 | 6 (78,57%) | 148 | Somente 6 compulsory faults |

*(Nota: em `tests/test_mmu.cpp`, a sequência pura de dados sem fetch também confirma `FIFO(3)=9 → FIFO(4)=10` e `LRU(3)=10 → LRU(4)=8`. No programa real executado na CPU, a presença do bloco de código 0 desloca o par anômalo em +1 quadro para `M = 4 → 5`, mantendo integralmente a violação da propriedade de inclusão pelo FIFO e a monotonicidade do LRU.)*

---

## 7. Pontos de Discussão Crítica por Figura (`results/figures/fig1..fig6`)

### `fig1_multicore_vs_baseline.{png,pdf}` — Escalabilidade Multicore vs. Baseline Single-Core
- **Por que 1-core multicore (`5.748` ciclos NP) é mais lento que o baseline (`4.508` ciclos)?** O baseline cobra apenas `1` acesso fixo de disco de `50` ciclos por job (`16 × 50 = 800` ciclos), ao passo que a MMU Tanenbaum realiza carga sob demanda por página (`99` *compulsory page faults* × `20` ciclos = `1.980` ciclos + `15 × 4 = 60` ciclos de troca de contexto). Já com **2 núcleos**, o simulador multicore supera o baseline em **1,52×–1,54×** (`2.924–2.972` vs. `4.508`), atingindo **3,02×** em 4 núcleos (`SJN: 1.491`) e **4,86×** em 8 núcleos (`FCFS/RR NP: 928`, throughput `17,24` vs. `3,55 proc/1000c`).
- **Speedup superlinear nos modos preemptivos (`RR` e `Prioridade`):** Em `n=1`, `RR` (`12.780` ciclos) e `Prioridade` (`12.804` ciclos) mantêm os 16 processos ativos simultaneamente disputando `64` frames (demanda total = `99` páginas → `297` faults e `106` *dirty write-backs*). Ao escalar para `4` e `8` núcleos, processos concluem e liberam seus quadros muito mais cedo (`releaseProcessFrames`), reduzindo drasticamente a contenção de working set (`297 → 241 → 146` faults em RR; `297 → 196 → 112` em Prioridade) e gerando **speedup superlinear** (`4,50×` em 4 cores e `11,18×` em 8 cores no RR; `5,22×` e `13,44×` na Prioridade) — fenômeno análogo ao *cache-size superlinear speedup* da literatura de sistemas paralelos.
- **Cauda de Amdahl em 8 núcleos:** Nos modos não preemptivos, a eficiência paralela cai de `90,8%–96,4%` (4 cores) para `70,0%–77,4%` (8 cores; ajuste de Amdahl $p = 0,9583$, fração serial efetiva `4,17%`). Com apenas 16 processos e 8 núcleos (2 processos/núcleo em média), os jobs mais longos (`job16_mem_stream_heavy` com `328` busy + `280` stall = `608` ciclos e `job08` com `463` ciclos) criam uma cauda de ociosidade ao final do lote, deixando parte dos 8 núcleos em `IDLE`.

### `fig2_schedulers_comparison.{png,pdf}` — Comparação das 4 Políticas × 2 Modos (4 Núcleos)
- **Efeito Comboio no FCFS vs. Otimalidade do SJN:** Como o lote coloca 4 jobs longos CPU-bound na frente (`PIDs 1..4`), o FCFS NP impõe `AWT = 489,13` e `ATT = 847,63` ciclos (com os 4 jobs curtos `PIDs 7..10` esperando `442..548` ciclos para rodar apenas `32..47` ciclos!). O **SJN** despacha primeiro os 4 jobs curtos (espera `0` ciclos), reduzindo o AWT em **22,5%** (`379,31`), o ATT em **13,0%** (`737,81`), o makespan em **5,8%** (`1.491` vs. `1.582`) e elevando a Justiça de Jain de `0,5488` para `0,8843`.
- **Trade-off Preempção vs. Throughput/Retorno:** No modo preemptivo (`Q=15`), **Round Robin** derruba o tempo médio de resposta em **5,2×** (`93,75` vs. `492,13` ciclos no FCFS NP) e maximiza a justiça (`Jain = 0,9378`), porém eleva AWT (`1.432,38`) e ATT (`2.129,88`) devido à soma de `238` trocas de contexto (`952` ciclos de CS) e `142` page faults adicionais por competição de working set.
- **Prioridade Preemptiva com Aging (`makespan = 2.455`, `ATT = 1.756,19`, `Resp = 99,13`, `Jain = 0,9326`):** entrega o melhor equilíbrio no modo preemptivo — resposta quase idêntica ao RR (`+5,4` ciclos), com **17,5% menor ATT** e **13,6% menor makespan** que o RR, pois conclui jobs de alta prioridade antes e reduz pressão de frames (`196` vs. `241` faults).

### `fig3_cpu_util_efficiency.{png,pdf}` — Utilização da CPU e Decomposição de Eficiência por Núcleo
- **Separação entre Utilização Total e Eficiência Útil:** No RR 4 cores com `64` frames (`results/gantt/rr_4cores/cores.csv`), a utilização média é **98,20%** (`Core 0: 100%, Core 1: 98,1%, Core 2: 96,0%, Core 3: 98,8%`), mas a **eficiência útil** é apenas **32,63%** (`busy = 3.708`), pois **57,2% dos ciclos são `MEM_STALL`** (`6.500` ciclos totais) e **8,4% são `CONTEXT_SWITCH`** (`952` ciclos).
- **Impacto da Pressão de Memória (`64` vs. `16` frames):** Ao restringir o pool para `16` frames (`results/gantt/rr_4cores_tightmem/cores.csv`), a utilização aparente sobe para **98,71%**, mas a eficiência útil desaba para **14,19%** porque **80,9% do tempo dos núcleos é consumido em `MEM_STALL`** (`21.140` ciclos de stall!) — demonstração clássica de *thrashing* onde "CPU 99% ocupada" mascara severa perda de trabalho útil.
- **Comparação com FCFS NP (64 frames):** Em `FCFS NP`, sem preempção nem *swap-out*, a eficiência útil quase dobra (**58,60%** vs. **32,63%**), evidenciando o custo real de concorrência sobre a hierarquia de memória.

### `fig4_quantum_sensitivity.{png,pdf}` — Sensibilidade ao Quantum (`Q = 5..100`, 4 Núcleos)
- **Comportamento no Round Robin:** Com `Q = 5` (quantum muito pequeno frente a `cs_cost = 4`), ocorrem **690 trocas de contexto** (`2.760` ciclos de CS, eficiência útil cai para `25,80%`), embora o tempo de resposta seja mínimo (`73,50` ciclos). Em `Q = 15`, as trocas caem 2,9× (`238`), melhorando makespan (`3.593 → 2.841`) e ATT (`2.694 → 2.130`). Em `Q = 50`, surge um vale não-monotônico (`makespan = 3.175`, `311` faults) pela sincronização desfavorável entre fatias longas dos jobs de varredura de memória competindo pelos `64` frames; em `Q = 100`, o comportamento aproxima-se do não preemptivo (`42` CS, makespan `2.514`, mas tempo de resposta sobe 3,2× para `238,19`).
- **Interação Quantum × Aging na Prioridade:** Com `Q = 5` e `agingInterval = 30`, o `Priority` surpreende com melhor makespan (`1.823`) e apenas `101` page faults (`1` *dirty write-back*) — porque o quantum curto faz jobs de alta prioridade (como os 4 jobs curtos) progredirem e concluírem antes de os jobs P5 acumularem promoções suficientes para inflar o conjunto de trabalho concorrente! À medida que `Q` cresce para `25–50`, a demora libera múltiplas promoções de *aging* simultâneas, elevando faults (`262–292`) e makespan (`2.887–3.005`), voltando a cair em `Q = 100` (`2.339`) quando jobs concluem dentro de poucas fatias.

### `fig5_memory_policies_belady.{png,pdf}` — Memória Tanenbaum (`FIFO` vs. `LRU` vs. `Clock`) + Anomalia de Belady
- **Vantagem consistente de LRU e Clock sobre FIFO:** Nos cenários de pressão moderada a média (`M = 12, 48, 64` em RR; `M = 8..32` em FCFS), **LRU supera amplamente o FIFO** por preservar páginas quentes dos 4 jobs de localidade temporal (`job09..job12`) e páginas `.text` compartilhadas em loops — chegando a **-29,7% de page faults** em RR (`M=64`) e **-40,5% em FCFS** (`M=24`).
- **Custo-benefício do algoritmo Clock (Segunda Chance):** Acompanha de perto o LRU em toda a curva (e chega a superá-lo pontualmente em `M=16, 24` no RR e `M=24, 32` no FCFS por proteger páginas recém-referenciadas de evicção prematura durante rajadas de varredura), exigindo apenas **1 bit de referência** por quadro e um ponteiro circular — validando a recomendação clássica de Tanenbaum para sistemas reais.
- **Painel (c) — Anomalia de Belady:** Reproduzida empiricamente na execução real da CPU+MMU sobre `belady_job.txt`: sob **FIFO**, aumentar a memória de `4` para `5` quadros **piora** os page faults de `12` para `13` (`+8,3%`, makespan `268 → 288`), enquanto **LRU** cai monotonicamente (`11 → 9`, makespan `248 → 208`) por satisfazer a propriedade de pilha (*stack algorithm*), e **Clock** mantém-se não-crescente (`12 → 12`).

### `fig6_gantt_4cores.{png,pdf}` — Diagrama de Gantt em 4 Núcleos (`FCFS` vs. `SJN` vs. `RR`)
- **Painel (a) FCFS NP (`1.582` ciclos):** mostra visualmente o **efeito comboio**: `Core 0..3` ficam bloqueados nos primeiros `323–463` ciclos pelos 4 jobs longos (`P1..P4`), adiando os 4 jobs curtos (`P7..P10`) para `t = 446..639`; no final (`t > 1211`), `Core 2` e `Core 3` ficam ociosos (`371` e `150` ciclos `IDLE`) enquanto `Core 0` finaliza `P16`.
- **Painel (b) SJN NP (`1.491` ciclos):** os 4 jobs curtos (`P7..P10`) executam imediatamente em `t = 0..87` nos 4 núcleos, esvaziando rapidamente a fila e proporcionando melhor balanceamento de cauda (ociosidade máxima cai de `371` para `108` ciclos no `Core 0`).
- **Painel (c) RR Preemptivo (`2.841` ciclos):** exibe o fatiamento justo em quanta de `15` ciclos intercalados por barras finas cinza-escuro (`CONTEXT_SWITCH`, 4 ciclos) e segmentos laranja hachurados (`MEM_STALL`, 20/40 ciclos) que se intensificam durante a fase de alta concorrência de páginas (`t = 400..2200`) e diminuem conforme processos terminam e liberam seus quadros físicos.
