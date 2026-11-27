# Contratos de Interface — Simulador Multicore & Memória Tanenbaum

Este documento congela as interfaces, invariantes, formatos de dados e divisão de propriedade de arquivos entre os módulos do simulador multicore (`kernel`, `memory`, `workloads` e `verifier`).

---

## 1. Modelo de Memória (Tanenbaum) e Proteção

### 1.1 Palavra e Fatiamento de Bits
- **Tamanho da palavra:** 16 bits (`uint16_t`) em toda a pilha (`CPU`, `MMU`, `RAM`, `swapImage`).
- **Divisão padrão do endereço lógico de 16 bits (`offsetBits = 4`):**
  - Bits `[15:4]` (12 bits): número do bloco lógico (`logicalBlock = logicalAddr >> offsetBits`).
  - Bits `[3:0]` (4 bits): deslocamento interno (`offset = logicalAddr & offsetMask`, com `offsetMask = (1 << offsetBits) - 1 = 0x000F`).
  - Tamanho do bloco: `blockSize = 1 << offsetBits = 16` palavras.
  - Dentro do alcance de 8 bits de `LOAD`/`STORE` (`0x00..0xFF`), cada processo acessa até **16 blocos lógicos distintos (blocos 0..15)**.
- **Tradução lógico → físico na RAM unificada (`TAM_RAM = 65536`):**
  ```text
  addrFisico = OS_RESERVED_MEM (512) + frameId * blockSize + offset
  ```
  - `frameId ∈ [0, numFrames - 1]`, com `numFrames <= MAX_USER_FRAMES` (`4064` para `blockSize = 16`).
  - Área `[0x0000..0x01FF]` (`0..511`) é estritamente reservada ao SO (`MMU::isAddressInOSArea`).

### 1.2 Proteção de Segmentos e Isolamento
1. **Isolamento entre processos:** cada processo possui sua própria `PageTable` e seu próprio `swapImage` (tamanho `logicalMemSize`, múltiplo de `blockSize`). Acessar `logicalAddr >= pcb.logicalMemSize` retorna `protectionError = true`.
2. **Área do SO:** nenhum quadro de usuário mapeia endereços físicos `< 512`.
3. **Proteção `.text` vs `.data` (NÍVEL DE PALAVRA — CRÍTICO):**
   - Os jobs compactos do baseline (`tests/job1_soma.txt`, `job2_vetor.txt`, `job3_loop.txt`) armazenam `.text` em `0x00..0x08` e `.data` em `0x0A..0x0F`, ou seja, **ambos coexistem no bloco lógico 0 (`0x00..0x0F`)**.
   - Portanto, a verificação contra escrita ilegal em código na `MMU::write()` **DEVE** ser feita no nível de palavra:
     ```cpp
     if (logicalAddr < pcb->codeSize) -> protectionError = true;
     ```
   - **NUNCA** bloqueie a página 0 inteira com base apenas em `PageTableEntry::isCode` quando `logicalAddr >= pcb->codeSize`.
   - Em `read(..., isFetch = true)`: buscar instrução fora de `[0, pcb->codeSize)` (ou fora de `logicalMemSize`) deve retornar `protectionError = true` apenas se fora de `logicalMemSize` (ou se `logicalAddr >= pcb->codeSize` caso o jump aponte para área de dados — manter `isFetch && logicalAddr >= pcb->codeSize` como `protectionError = true` garante proteção NX/execução de dados!).

### 1.3 Custos de Acesso, Substituição e Encerramento
- `MemoryAccessResult`:
  - **Page Hit:** `cycles = 1`, `stallCycles = 0`, `pageFault = false`, `dirtyWriteBack = false`.
  - **Page Fault (quadro livre ou vítima limpa):** `cycles = 1`, `stallCycles = pageFaultCost` (padrão `20`), `pageFault = true`, `dirtyWriteBack = false`.
  - **Page Fault (vítima suja `dirty == true`):** copia bloco da vítima de volta ao `swapImage` do processo dono, invalida a entrada da vítima, incrementa `swapOuts` e `dirtyWriteBacks` (tanto na `MMUStats` quanto no PCB dono da vítima), e retorna `cycles = 1`, `stallCycles = pageFaultCost + writeBackCost` (padrão `20 + 20 = 40`), `pageFault = true`, `dirtyWriteBack = true`.
- **Liberação ao encerrar processo (`MMU::releaseProcessFrames(pid, writeBackDirty = true)`):**
  - Sincroniza quaisquer páginas sujas do processo encerrado de volta ao seu `swapImage` antes de liberar os quadros físicos, preservando o estado final das variáveis para `readLogicalDirect(pid, addr)` e `self-check`.
  - Esse flush de encerramento **NÃO** incrementa `swapOuts` nem `dirtyWriteBacks` (que medem exclusivamente evicções causadas por pressão de memória durante a execução).
- **Políticas de substituição (`FIFO`, `LRU`, `CLOCK`):**
  - Escopo global sobre o pool de `M` frames compartilhado pelos `n` núcleos.
  - Desempate determinístico em acessos/cargas no mesmo ciclo global via ordem interna monotônica (`loadQueue_` em FIFO, `accessSeq_` em LRU, `clockHand_` em Clock).

---

## 2. Contrato de CPU, Core e Invariantes de Ciclos

### 2.1 `ControlUnit::step` e `CPU::step` via `IMemoryBus`
- Modo legado (`CPU::step()`, `ControlUnit::step(regBank, ula)`) permanece 100% intacto para as 6 suítes de testes do baseline.
- Modo multicore (`CPU::step(IMemoryBus&, int pid, uint64_t currentCycle)`):
  - **Endereçamento puramente lógico:** `PC`, `OP_LOAD`, `OP_STORE`, `OP_BEQ` e `OP_JUMP` usam endereços lógicos diretos (SEM `+ OS_RESERVED_MEM`).
  - **Zero estado global:** nunca altera `RAM[]`, `clockGlobal`, `instExecutadas`, `acessosMemoria` ou `acessosDisco`.
  - **Contabilização de `StepResult::busyCycles`:**
    - `OP_ADD`, `OP_SUB`, `OP_AND`, `OP_OR`, `OP_BEQ`, `OP_JUMP`, `OP_HALT`: `busyCycles = 1` (apenas fetch).
    - `OP_LOAD`, `OP_STORE`: `busyCycles = 2` (fetch + acesso a dado).
  - `StepResult::stallCycles`: soma dos `stallCycles` do fetch e, se houver, do `LOAD`/`STORE`.
  - Erros de proteção, opcode inválido ou registrador fora de `[0..7]` retornam `StepResult{error=true, halted=true}` sem lançar exceção não tratada.

### 2.2 Regras do Motor Lockstep e Troca de Contexto
1. **Lote fixo em `t = 0`:** `Kernel::loadBatch()` / `Kernel::loadBatchFromJobs()` só são permitidos antes de `Kernel::run()`. Nenhuma API admite processos durante a simulação.
2. **Ordem determinística por ciclo `globalCycle = 1, 2, ...`:**
   - Avalia preempção em núcleos na fronteira de instrução (`core.canBePreempted()`) em ordem `0..n-1`.
   - Despacha processos `READY` para núcleos ociosos (`core.isIdle()`) em ordem `0..n-1`.
   - Executa `core.tick(*mmu_, globalCycle)` em ordem `0..n-1`.
   - Para todos os processos em `ProcessState::READY`: incrementa `waitingCycles++` e chama `scheduler_->onTickWaiting(globalCycle)` (para aging em `PRIORITY`).
   - Recolhe processos finalizados (`core.hasProcessFinished()`), registra `completionCycle = globalCycle` e chama `mmu_->releaseProcessFrames(pid, true)`.
   - Se `config.traceEnabled`, grava um `TimelineEvent{globalCycle, coreId, activePid, state}` por núcleo.
3. **Troca de contexto (`contextSwitchCost`, padrão 4 ciclos):**
   - **Primeira carga fria** de cada núcleo (`!hasRunBefore`): custo `0` ciclos (entra direto em `RUNNING`).
   - **Trocas subsequentes** (`hasRunBefore == true` e `csCost > 0`): o núcleo entra em `CONTEXT_SWITCH` por `csCost` ciclos com `pendingPcb = nextPcb`, creditando cada ciclo em `core.ctxSwitchCycles++` e `nextPcb->ctxSwitchCycles++` (e **não** em `waitingCycles` de `nextPcb`, pois `nextPcb` já foi retirado da fila `READY`).
   - **Sem preempção inútil:** nunca preempta se `!scheduler_->hasReady()`.
   - **Decremento de quantum:** `pcb->quantumRemaining` é decrementado **exclusivamente** em ciclos `RUNNING` (nunca em `MEM_STALL` ou `CONTEXT_SWITCH`).
   - **Aging (`PRIORITY` preemptivo):** quando `agingEnabled == true`, a cada `agingInterval` ciclos acumulados em `READY`, `waitingSinceAging` reseta e `effectivePriority = max(MIN_PRIORITY, effectivePriority - 1)`. Ao ser despachado para um núcleo, `waitingSinceAging` zera e `effectivePriority` promovida é mantida durante o quantum atribuído (evitando re-preempção imediata de 0 instruções / *livelock*), sendo restaurada para a `priority` base na preempção ou ao esgotar o quantum.
4. **Limpeza de instrução de múltiplos ciclos (`LOAD`/`STORE` + `MEM_STALL`):**
   - Quando `cpu_.step()` retorna `stallCycles > 0`, o núcleo consome primeiro todos os `stallCycles` em `MEM_STALL` e em seguida os `busyCycles` em `RUNNING`.
   - Preempção só é avaliada quando `execCyclesRemaining == 0` e `stallCyclesRemaining == 0` (fronteira limpa de instrução).

### 2.3 Invariantes Matemáticos Exatos (Verificados em Testes)
- **Por núcleo $k \in \{0, \dots, n-1\}$:**
  $$T_{\text{makespan}} = C_{\text{busy},k} + C_{\text{idle},k} + C_{\text{cs},k} + C_{\text{stall},k}$$
- **Por processo $i \in \{1, \dots, P\}$:**
  $$t_{\text{fim},i} = W_i + T_{\text{busy},i} + T_{\text{stall},i} + T_{\text{cs},i}$$
  com $t_{\text{chegada},i} = 0$, $\text{Turnaround}_i = t_{\text{fim},i}$ e $\text{Response}_i = t_{\text{firstRun},i}$.
- **Métricas obrigatórias:**
  - `avg_waiting_time` = $\frac{1}{P}\sum W_i$
  - `avg_turnaround_time` = $\frac{1}{P}\sum t_{\text{fim},i}$
  - `avg_cpu_utilization` = $\frac{1}{n}\sum_k \frac{C_{\text{busy},k} + C_{\text{stall},k} + C_{\text{cs},k}}{T_{\text{makespan}}} \times 100$
  - `avg_useful_efficiency` = $\frac{1}{n}\sum_k \frac{C_{\text{busy},k}}{T_{\text{makespan}}} \times 100$
  - `throughput_per_1000_cycles` = $\frac{P}{T_{\text{makespan}}} \times 1000$

---

## 3. Formato de Metadados dos Jobs (`.txt`)

Os arquivos de job mantêm 100% de retrocompatibilidade com o `JobParser` do baseline. Metadados opcionais são declarados em comentários `//` (preferencialmente no cabeçalho do arquivo, antes das instruções):

```text
// @priority 2
// @burst 120
```

- **`// @priority N`**: inteiro `N ∈ [1, 5]` (`1` = maior prioridade, `5` = menor prioridade). Valores fora do intervalo são limitados (`clamp`) para `[1, 5]`. Se ausente: `priority = 3` (`DEFAULT_PRIORITY`).
- **`// @burst M`**: inteiro sem sinal `M >= 1` indicando a estimativa inicial de ciclos de CPU para SJN/SRTN. Se ausente (`hasExplicitBurst == false`): fallback automático para `estimatedBurst = max(1, instrucoes.size())`.
- Diretivas são insensíveis a maiúsculas/minúsculas (`@priority` / `@PRIORITY`, `@burst` / `@BURST`) e ignoram espaços extras antes/depois.
- Qualquer outro comentário `// ...` continua sendo ignorado normalmente.
- **Manifesto de lote (opcional, `.csv` ou `.list`):** uma linha por arquivo de job (ignorando linhas vazias e comentários `#`), opcionalmente permitindo `caminho_arquivo,priority,burst` para sobrescrever metadados sem duplicar arquivos.

---

## 4. Schema Exato dos Arquivos CSV

Todos os CSVs usam vírgula (`,`) como delimitador, ponto (`.`) como separador decimal, sem espaços extras ao redor das vírgulas e final de linha LF (`\n`). Valores reais são formatados com precisão fixa (`4` casas decimais para médias/percentuais/IPC/fairness).

### 4.1 `summary.csv` (1 linha por cenário; suporta `--append-summary`)
Colunas exatas (30 colunas):
```csv
cores,policy,mode,quantum,aging_enabled,aging_interval,cs_cost,mem_policy,frames,offset_bits,pf_cost,wb_cost,num_processes,makespan,total_instructions,avg_waiting_time,avg_turnaround_time,avg_response_time,avg_cpu_utilization,avg_useful_efficiency,throughput_per_1000_cycles,global_ipc,total_context_switches,total_migrations,page_hits,page_faults,page_hit_rate_pct,swap_outs,dirty_writebacks,jain_fairness
```
*(Total: 30 colunas; booleanos como `0` ou `1`; strings canônicas `FCFS|SJN|RR|PRIORITY`, `NON_PREEMPTIVE|PREEMPTIVE`, `FIFO|LRU|CLOCK`.)*

### 4.2 `processes.csv` (1 linha por processo, ordenado por `pid`)
Colunas exatas (30 colunas):
```csv
pid,name,priority,estimated_burst,arrival_cycle,first_run_cycle,completion_cycle,waiting_time,turnaround_time,response_time,cpu_busy_cycles,mem_stall_cycles,ctx_switch_cycles,context_switches,migrations,instructions_executed,page_hits,page_faults,swap_outs,dirty_writebacks,status,final_pc,final_r0,final_r1,final_r2,final_r3,final_r4,final_r5,final_r6,final_r7
```
- `status`: `OK` se `halted && !kernelError`, ou `ERROR` se `kernelError`.
- `final_r0..final_r7`: registradores finais em hexadecimal `0xXXXX`.
- `final_pc`: hexadecimal `0x0000` (4 dígitos maiúsculos) ou inteiro decimal — padrão: hexadecimal `0xXXXX` (ex.: `0x0005`).

### 4.3 `cores.csv` (1 linha por núcleo, ordenado por `core_id`)
Colunas exatas (10 colunas):
```csv
core_id,busy_cycles,idle_cycles,ctx_switch_cycles,mem_stall_cycles,instructions_executed,context_switches,utilization_pct,useful_efficiency_pct,ipc
```

### 4.4 `timeline.csv` (gerado quando `--trace` está ativo)
Colunas exatas (4 colunas):
```csv
cycle,core_id,pid,state
```
- `pid`: `-1` quando `state == IDLE`.
- `state`: `IDLE`, `RUNNING`, `CONTEXT_SWITCH` ou `MEM_STALL`.

---

## 5. Divisão de Propriedade de Arquivos (Workers do Swarm)

Para evitar conflitos de edição paralela após o congelamento da Fase 1:

| Worker | Arquivos de Propriedade Exclusiva | Dependências (Somente Leitura) |
|---|---|---|
| **`architect`** (Fase 1 — concluída) | `src/defines.hpp`, `src/core/sim_config.hpp`, `src/memory/memory_bus.hpp`, `src/memory/page_table.hpp`, `src/memory/replacement_policy.hpp`, `src/memory/mmu.hpp`, `src/scheduler/pcb.hpp`, `src/scheduler/scheduler.hpp`, `src/core/core.hpp`, `src/core/kernel.hpp`, `src/metrics/metrics_collector.hpp`, `src/metrics/reporter_csv.hpp`, `loader/clock_types.hpp`, `src/cpu/control/control_unit.{hpp,cpp}`, `src/cpu/cpu.{hpp,cpp}`, `docs/interfaces.md` | Baseline (`register_bank`, `ula`, `memory.hpp`) |
| **`memory`** | `src/memory/replacement_policy.cpp`, `src/memory/mmu.cpp`, `tests/test_mmu.cpp` | `mmu.hpp`, `page_table.hpp`, `replacement_policy.hpp`, `memory_bus.hpp`, `pcb.hpp`, `defines.hpp` |
| **`kernel`** | `src/scheduler/scheduler.cpp`, `src/core/core.cpp`, `src/core/kernel.cpp`, `src/metrics/metrics_collector.cpp`, `src/metrics/reporter_csv.cpp`, `main.cpp` | Todos os headers congelados + `loader/parser.hpp`, `loader/batch_manager.hpp` |
| **`workloads`** | `loader/parser.{hpp,cpp}` (extensão `// @priority`, `// @burst` e manifesto), `scripts/gen_workloads.py`, `workloads/lote_principal/*.txt`, `workloads/belady/*.txt`, `scripts/run_experiments.py`, `scripts/plot_results.py` | `loader/clock_types.hpp`, `docs/interfaces.md` |
| **`verifier`** | `tests/test_scheduler.cpp`, `tests/test_multicore.cpp`, `Makefile`, `README.md` | Todos os módulos implementados e `docs/interfaces.md` |

> **Regra de ouro:** nenhum worker altera headers congelados pela Fase 1 sem coordenação explícita no board (`@architect` / `@coordinator`).
