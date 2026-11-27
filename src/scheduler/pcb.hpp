#ifndef PCB_HPP
#define PCB_HPP

#include "../cpu/registers/register_bank.hpp"
#include "../defines.hpp"
#include "../memory/page_table.hpp"
#include <cstdint>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Estados do Ciclo de Vida de um Processo (ProcessState)
 * ============================================================================
 * Fluxo no simulador multicore de lote fixo:
 *   NEW (carregado do disco antes de t=0) -> READY (admitido em t=0)
 *   <-> RUNNING (alocado a um núcleo) -> TERMINATED (HALT ou erro fatal)
 */
enum class ProcessState {
    NEW,
    READY,
    RUNNING,
    TERMINATED
};

inline const char* processStateToString(ProcessState state) noexcept {
    switch (state) {
        case ProcessState::NEW:        return "NEW";
        case ProcessState::READY:      return "READY";
        case ProcessState::RUNNING:    return "RUNNING";
        case ProcessState::TERMINATED: return "TERMINATED";
    }
    return "UNKNOWN";
}

/**
 * ============================================================================
 * @brief Bloco de Controle de Processo (ProcessControlBlock — PCB)
 * ============================================================================
 * Mantém todo o contexto arquitetural, tabela de páginas, imagem de swap em
 * disco e telemetria de um processo no simulador multicore.
 *
 * INVARIANTE EXATO DE CICLOS POR PROCESSO:
 *   completionCycle == waitingCycles + cpuBusyCycles + memStallCycles + ctxSwitchCycles
 *
 * PROTEÇÃO DE SEGMENTO `.text` (NÍVEL DE PALAVRA):
 *   Os endereços lógicos `[0, codeSize)` pertencem ao segmento de código `.text`
 *   (somente leitura/execução). Endereços `[codeSize, logicalMemSize)` podem ser
 *   lidos e escritos (`.data`). Como jobs compactos (incluindo os 3 jobs do
 *   baseline) colocam `.text` em `0x00..0x08` e `.data` em `0x0A..0x0F` dentro
 *   do mesmo bloco lógico 0, a MMU verifica escrita ilegal com `logicalAddr < codeSize`.
 */
struct ProcessControlBlock {
    // --- Identificação e Parâmetros de Escalonamento ---
    int pid                    = 0;                ///< Identificador único do processo (1..P)
    std::string name;                              ///< Nome/caminho do arquivo de job
    int priority               = DEFAULT_PRIORITY; ///< Prioridade base (1 = mais alta, 5 = mais baixa)
    int effectivePriority      = DEFAULT_PRIORITY; ///< Prioridade efetiva atual (modificada por aging)
    uint32_t estimatedBurst    = 0;                ///< Estimativa inicial de burst (ciclos) para SJN
    uint32_t remainingBurst    = 0;                ///< Burst restante estimado (ciclos) para SRTN
    uint32_t waitingSinceAging = 0;                ///< Ciclos acumulados em READY desde o último aging

    // --- Estado e Alocação em Núcleo ---
    ProcessState state        = ProcessState::NEW; ///< Estado atual no ciclo de vida
    int currentCore           = -1;                ///< ID do núcleo atual (-1 se não alocado)
    int lastCore              = -1;                ///< Último núcleo em que executou (rastreio de migração)
    uint32_t quantumRemaining = 0;                 ///< Ciclos RUNNING restantes no quantum atual

    // --- Contexto de Hardware (salvo/restaurado na troca de contexto) ---
    CPUContext context{{0, 0, 0, 0, 0, 0, 0, 0}, 0, 0}; ///< R0..R7, PC lógico (inicia em 0) e IR
    bool halted               = false;                  ///< true quando executou OP_HALT
    bool kernelError          = false;                  ///< true se abortado por erro de proteção/opcode/limite
    std::string errorMessage;                           ///< Descrição do erro fatal, se houver

    // --- Espaço de Endereçamento e Memória Virtual (Modelo Tanenbaum) ---
    PageTable pageTable;                       ///< Tabela de páginas do processo
    uint16_t codeSize         = 0;             ///< Palavras de código `.text` em `[0, codeSize)`
    uint16_t logicalMemSize   = 0;             ///< Tamanho total do espaço lógico (múltiplo de blockSize)
    std::vector<uint16_t> swapImage;           ///< Backing store completo em disco (`size() == logicalMemSize`)
    std::vector<uint16_t> dataAddresses;       ///< Endereços lógicos de `.data` (útil para self-check)

    // --- Telemetria de Execução e Memória ---
    uint64_t arrivalCycle         = 0;  ///< Ciclo de admissão (sempre 0: lote fixo)
    int64_t  firstRunCycle        = -1; ///< Primeiro ciclo em que executou em um núcleo (-1 se ainda não rodou)
    uint64_t completionCycle      = 0;  ///< Ciclo global em que atingiu TERMINATED
    uint64_t cpuBusyCycles        = 0;  ///< Ciclos efetivamente em RUNNING
    uint64_t waitingCycles        = 0;  ///< Ciclos aguardando na fila READY
    uint64_t memStallCycles       = 0;  ///< Ciclos parado em MEM_STALL (page fault / write-back)
    uint64_t ctxSwitchCycles      = 0;  ///< Ciclos gastos em CONTEXT_SWITCH para entrar em um núcleo
    uint32_t contextSwitches      = 0;  ///< Número de trocas de contexto sofridas/realizadas
    uint32_t migrations           = 0;  ///< Número de vezes que mudou de núcleo (currentCore != lastCore)
    uint64_t instructionsExecuted = 0;  ///< Total de instruções concluídas
    uint64_t pageHits             = 0;  ///< Total de acessos resolvidos na RAM (page hits)
    uint64_t pageFaults           = 0;  ///< Total de faltas de página sofridas pelo processo
    uint64_t swapOuts             = 0;  ///< Total de páginas deste processo removidas da RAM (vítima)
    uint64_t dirtyWriteBacks      = 0;  ///< Total de write-backs de páginas sujas deste processo

    /** Retorna o Turnaround Time (tempo de retorno = completionCycle - arrivalCycle). */
    uint64_t turnaroundTime() const noexcept {
        return completionCycle - arrivalCycle;
    }

    /** Retorna o Response Time (firstRunCycle - arrivalCycle), ou -1 se nunca executou. */
    int64_t responseTime() const noexcept {
        return (firstRunCycle >= 0)
            ? (firstRunCycle - static_cast<int64_t>(arrivalCycle))
            : -1;
    }

    /** Verifica o invariante exato de contabilização de ciclos do processo. */
    bool checkCycleInvariant() const noexcept {
        return completionCycle ==
               (waitingCycles + cpuBusyCycles + memStallCycles + ctxSwitchCycles);
    }
};

#endif // PCB_HPP
