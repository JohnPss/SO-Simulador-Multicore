#ifndef KERNEL_HPP
#define KERNEL_HPP

#include "../../loader/clock_types.hpp"
#include "../memory/mmu.hpp"
#include "../metrics/metrics_collector.hpp"
#include "../scheduler/pcb.hpp"
#include "../scheduler/scheduler.hpp"
#include "core.hpp"
#include "sim_config.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Evento de Linha do Tempo para Diagrama de Gantt (TimelineEvent)
 * ============================================================================
 */
struct TimelineEvent {
    uint64_t cycle  = 0;               ///< Ciclo global (>= 1)
    int coreId      = 0;               ///< ID do núcleo [0..numCores-1]
    int pid         = -1;              ///< PID ativo no núcleo (-1 se IDLE)
    CoreState state = CoreState::IDLE; ///< Estado do núcleo neste ciclo
};

/**
 * ============================================================================
 * @brief Resultado Completo de uma Simulação Multicore (SimulationResult)
 * ============================================================================
 */
struct SimulationResult {
    SimConfig config;
    uint64_t makespan = 0;
    std::vector<ProcessMetrics> processes;
    std::vector<CoreMetrics> cores;
    MMUStats mmuStats{};
    GlobalMetrics globalMetrics{};
    std::vector<TimelineEvent> timeline;
    bool selfCheckPassed = true;
    std::string selfCheckReport;
};

/**
 * ============================================================================
 * @brief Kernel / Orquestrador Multicore Determinístico (Kernel)
 * ============================================================================
 * Responsabilidades:
 * 1. Lote Fixo em t=0: `loadBatch()` / `loadBatchFromJobs()` carrega TODOS os
 *    programas do disco antes do início do clock global. Não existe nenhuma API
 *    para admitir novos processos durante a execução (`run()`), respeitando
 *    estritamente a restrição do enunciado.
 * 2. Motor Determinístico Lockstep (Ciclo a Ciclo):
 *    Enquanto existirem processos não terminados:
 *    - Incrementa `globalCycle_`.
 *    - Avalia preempções em núcleos na fronteira de instrução (`canBePreempted()`).
 *    - Despacha processos da fila global READY para núcleos ociosos em ordem
 *      crescente `0..n-1`.
 *    - Avança 1 ciclo em cada núcleo (`core.tick(*mmu_, globalCycle_)`).
 *    - Contabiliza `waitingCycles++` para todos os processos em READY e invoca
 *      `scheduler_->onTickWaiting(globalCycle_)` (para aging determinístico).
 *    - Recolhe processos finalizados (`hasProcessFinished()`), libera quadros
 *      na MMU (`releaseProcessFrames(pid, true)`) e registra `completionCycle`.
 *    - Registra `TimelineEvent` por núcleo se `config_.traceEnabled == true`.
 * 3. Self-Check Opcional: reexecuta cada job no caminho de dados do baseline
 *    single-core original (CPU::step() legado + RAM linear global) e compara
 *    registradores, PC, todo o espaço lógico de memória e nº de instruções.
 */
class Kernel {
private:
    SimConfig config_;
    uint64_t globalCycle_     = 0;
    bool batchLoaded_         = false;
    bool simulationStarted_   = false;
    bool simulationFinished_  = false;

    std::vector<JobData> loadedJobs_; ///< Cópia dos jobs carregados (usada no self-check)
    std::vector<std::unique_ptr<ProcessControlBlock>> pcbs_;
    std::vector<Core> cores_;
    std::unique_ptr<MMU> mmu_;
    std::unique_ptr<IScheduler> scheduler_;
    std::vector<TimelineEvent> timeline_;
    SimulationResult result_;

    /** Inicializa um PCB + swapImage + PageTable a partir de um JobData em t=0. */
    std::unique_ptr<ProcessControlBlock> buildPcbFromJob(int pid, const JobData& job) const;

    /** Retorna true quando todos os PCBs atingiram ProcessState::TERMINATED. */
    bool allProcessesTerminated() const noexcept;

public:
    explicit Kernel(const SimConfig& config);

    /**
     * @brief Carrega o lote fixo de arquivos `.txt` do disco em t=0 (antes de run()).
     * Rejeita chamadas se a simulação já tiver iniciado (proibição de novos processos).
     * @return true se todos os arquivos foram lidos com sucesso.
     */
    bool loadBatch(const std::vector<std::string>& jobFiles);

    /**
     * @brief Carrega um lote fixo a partir de objetos `JobData` em memória (útil em testes).
     * Rejeita chamadas se a simulação já tiver iniciado.
     */
    bool loadBatchFromJobs(const std::vector<JobData>& jobs);

    /**
     * @brief Executa a simulação determinística ciclo-a-ciclo até todos os processos
     * terminarem e retorna o resultado consolidado.
     */
    SimulationResult run();

    /**
     * @brief Valida o estado final (R0..R7, PC, memória lógica completa e nº de
     * instruções) de todos os processos contra a execução de cada job no caminho
     * de dados do baseline single-core original (sem MMU, escalonador ou preempção).
     */
    bool runSelfCheck(std::string& reportOut) const;

    // --- Getters ---
    const SimulationResult& getResult() const noexcept { return result_; }
    const SimConfig& getConfig() const noexcept { return config_; }
    const MMU& getMMU() const noexcept { return *mmu_; }
    const std::vector<std::unique_ptr<ProcessControlBlock>>& getPCBs() const noexcept { return pcbs_; }
    uint64_t getGlobalCycle() const noexcept { return globalCycle_; }
};

#endif // KERNEL_HPP
