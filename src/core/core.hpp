#ifndef CORE_HPP
#define CORE_HPP

#include "../cpu/cpu.hpp"
#include "../defines.hpp"
#include "../memory/memory_bus.hpp"
#include "../scheduler/pcb.hpp"
#include <cstdint>
#include <string>

/**
 * ============================================================================
 * @brief Estados Operacionais de um Núcleo Físico (CoreState)
 * ============================================================================
 * Em cada ciclo global `1..makespan`, todo núcleo encontra-se em exatamente um
 * destes 4 estados, garantindo o invariante exato:
 *   makespan == busyCycles + idleCycles + ctxSwitchCycles + memStallCycles
 */
enum class CoreState {
    IDLE,           ///< Sem processo alocado (fila READY vazia)
    RUNNING,        ///< Executando instrução útil do processo atual
    CONTEXT_SWITCH, ///< Salvando/restaurando CPUContext + trocando PTBR
    MEM_STALL       ///< Aguardando resolução de Page Fault / Dirty Write-Back
};

inline const char* coreStateToString(CoreState state) noexcept {
    switch (state) {
        case CoreState::IDLE:           return "IDLE";
        case CoreState::RUNNING:        return "RUNNING";
        case CoreState::CONTEXT_SWITCH: return "CONTEXT_SWITCH";
        case CoreState::MEM_STALL:      return "MEM_STALL";
    }
    return "UNKNOWN";
}

/**
 * ============================================================================
 * @brief Núcleo Físico de Processamento SMP (Core)
 * ============================================================================
 * Encapsula uma instância independente de `CPU` (RegisterBank + ULA + UC), o
 * estado da máquina de ciclos do núcleo, os ponteiros para o processo atual /
 * em transição de contexto e os contadores exatos de telemetria por núcleo.
 *
 * Regras de troca de contexto:
 * - Primeira carga fria (`!hasRunBefore_`): carrega o primeiro processo direto
 *   em `RUNNING` com custo 0 (sem contexto anterior para salvar).
 * - Trocas subsequentes (`hasRunBefore_ == true` e `csCost > 0`): o núcleo
 *   entra em `CONTEXT_SWITCH` por `csCost` ciclos (padrão 4), creditando esses
 *   ciclos tanto em `core.ctxSwitchCycles_` quanto em `pendingPcb_->ctxSwitchCycles`.
 * - `quantumRemaining` do processo é decrementado exclusivamente em ciclos
 *   `RUNNING` (nunca durante `MEM_STALL` ou `CONTEXT_SWITCH`).
 */
class Core {
private:
    int coreId_;                             ///< Identificador do núcleo [0..numCores-1]
    CPU cpu_;                                ///< Hardware privado deste núcleo
    CoreState state_ = CoreState::IDLE;      ///< Estado operacional atual
    ProcessControlBlock* currentPcb_ = nullptr; ///< Processo executando (RUNNING / MEM_STALL)
    ProcessControlBlock* pendingPcb_ = nullptr; ///< Processo sendo carregado (CONTEXT_SWITCH)

    // --- Contadores Exatos de Ciclos por Núcleo ---
    uint64_t busyCycles_           = 0;
    uint64_t idleCycles_           = 0;
    uint64_t ctxSwitchCycles_      = 0;
    uint64_t memStallCycles_       = 0;
    uint64_t instructionsExecuted_ = 0;
    uint32_t contextSwitches_      = 0;

    // --- Temporizadores Internos do Ciclo Determinístico ---
    uint32_t execCyclesRemaining_  = 0;     ///< Ciclos RUNNING restantes da instrução em andamento
    uint32_t stallCyclesRemaining_ = 0;     ///< Ciclos MEM_STALL restantes do page fault atual
    uint32_t csCyclesRemaining_    = 0;     ///< Ciclos CONTEXT_SWITCH restantes da troca atual
    bool hasRunBefore_             = false; ///< false antes da primeira carga fria; true após
    bool pendingHaltAfterExec_     = false; ///< Marca término ao zerar execCyclesRemaining_
    bool pendingErrorAfterExec_    = false; ///< Marca erro fatal ao concluir passo
    std::string pendingErrorMsg_;           ///< Mensagem de erro associada a pendingErrorAfterExec_

    /** Restaura o CPUContext do PCB na CPU privada e atualiza estado/migração. */
    void loadContextToCPU(ProcessControlBlock* pcb, uint32_t quantum, uint64_t currentCycle);

public:
    explicit Core(int id);

    /** Reinicia completamente o núcleo e todos os seus contadores. */
    void reset();

    /**
     * @brief Atribui um processo READY a este núcleo (ocioso ou após preempção).
     * Se `!hasRunBefore_` ou `csCost == 0`, ativa imediatamente em RUNNING.
     * Caso contrário, entra em `CONTEXT_SWITCH` por `csCost` ciclos com `pendingPcb_ = pcb`.
     */
    void assignProcess(ProcessControlBlock* pcb, uint32_t quantum,
                       uint32_t csCost, uint64_t currentCycle);

    /**
     * @brief Preempta o processo atual em `currentPcb_`, salvando seu CPUContext
     * de volta no PCB, atualizando `lastCore` e devolvendo o ponteiro para o Kernel
     * re-enfileirar em READY.
     */
    ProcessControlBlock* preemptProcess();

    /**
     * @brief Avança exatamente 1 ciclo global neste núcleo (lockstep).
     * Atualiza exatamente 1 contador do núcleo e, se houver processo associado,
     * exatamente 1 contador correspondente no PCB.
     */
    void tick(IMemoryBus& memBus, uint64_t currentCycle);

    /** Retorna true se o núcleo está completamente ocioso (sem currentPcb nem pendingPcb). */
    bool isIdle() const noexcept;

    /** Retorna true se o núcleo está no estado RUNNING. */
    bool isRunning() const noexcept;

    /**
     * @brief Retorna true se o processo atual está em uma fronteira de instrução
     * limpa (`RUNNING`, `execCyclesRemaining_ == 0`, sem stall pendente e vivo),
     * pronto para ser avaliado quanto à preempção.
     */
    bool canBePreempted() const noexcept;

    /** Retorna true se `currentPcb_` concluiu (halted ou kernelError) neste ciclo. */
    bool hasProcessFinished() const noexcept;

    /**
     * @brief Salva o contexto final do processo concluído, desvincula-o do núcleo
     * (deixando o núcleo IDLE) e retorna o ponteiro do PCB finalizado.
     */
    ProcessControlBlock* releaseFinishedProcess(uint64_t currentCycle);

    // --- Getters de Inspeção e Telemetria ---
    int getCoreId() const noexcept { return coreId_; }
    CoreState getState() const noexcept { return state_; }
    ProcessControlBlock* getCurrentPcb() const noexcept { return currentPcb_; }
    ProcessControlBlock* getPendingPcb() const noexcept { return pendingPcb_; }

    /** Retorna o PID associado ao núcleo neste ciclo (current, pending ou -1 se IDLE). */
    int getActivePid() const noexcept {
        if (currentPcb_ != nullptr) return currentPcb_->pid;
        if (pendingPcb_ != nullptr) return pendingPcb_->pid;
        return -1;
    }

    uint64_t getBusyCycles() const noexcept { return busyCycles_; }
    uint64_t getIdleCycles() const noexcept { return idleCycles_; }
    uint64_t getCtxSwitchCycles() const noexcept { return ctxSwitchCycles_; }
    uint64_t getMemStallCycles() const noexcept { return memStallCycles_; }
    uint64_t getInstructionsExecuted() const noexcept { return instructionsExecuted_; }
    uint32_t getContextSwitches() const noexcept { return contextSwitches_; }
    bool hasRunBefore() const noexcept { return hasRunBefore_; }

    CPU& getCPU() noexcept { return cpu_; }
    const CPU& getCPU() const noexcept { return cpu_; }
};

#endif // CORE_HPP
