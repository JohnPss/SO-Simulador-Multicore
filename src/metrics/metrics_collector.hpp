#ifndef METRICS_COLLECTOR_HPP
#define METRICS_COLLECTOR_HPP

#include "../core/core.hpp"
#include "../core/sim_config.hpp"
#include "../memory/mmu.hpp"
#include "../scheduler/pcb.hpp"
#include <cstdint>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Métricas Consolidadas de um Núcleo Físico (CoreMetrics)
 * ============================================================================
 */
struct CoreMetrics {
    int coreId                    = 0;
    uint64_t busyCycles           = 0;
    uint64_t idleCycles           = 0;
    uint64_t ctxSwitchCycles      = 0;
    uint64_t memStallCycles       = 0;
    uint64_t instructionsExecuted = 0;
    uint32_t contextSwitches      = 0;
    double utilizationPct         = 0.0; ///< (busy + stall + cs) / makespan * 100
    double usefulEfficiencyPct    = 0.0; ///< busy / makespan * 100
    double ipc                    = 0.0; ///< instructions / makespan
};

/**
 * ============================================================================
 * @brief Métricas Consolidadas de um Processo (ProcessMetrics)
 * ============================================================================
 */
struct ProcessMetrics {
    int pid                       = 0;
    std::string name;
    int priority                  = DEFAULT_PRIORITY;
    uint32_t estimatedBurst       = 0;
    uint64_t arrivalCycle         = 0;
    int64_t  firstRunCycle        = -1;
    uint64_t completionCycle      = 0;
    uint64_t waitingTime          = 0;
    uint64_t turnaroundTime       = 0;
    int64_t  responseTime         = -1;
    uint64_t cpuBusyCycles        = 0;
    uint64_t memStallCycles       = 0;
    uint64_t ctxSwitchCycles      = 0;
    uint32_t contextSwitches      = 0;
    uint32_t migrations           = 0;
    uint64_t instructionsExecuted = 0;
    uint64_t pageHits             = 0;
    uint64_t pageFaults           = 0;
    uint64_t swapOuts             = 0;
    uint64_t dirtyWriteBacks      = 0;
    bool halted                   = false;
    bool kernelError              = false;
    std::string errorMessage;
    CPUContext finalContext{{0, 0, 0, 0, 0, 0, 0, 0}, 0, 0};
};

/**
 * ============================================================================
 * @brief Métricas Globais da Simulação (GlobalMetrics)
 * ============================================================================
 * Inclui as 5 métricas obrigatórias do enunciado + métricas complementares:
 * 1. avgWaitingTime          (Tempo Médio de Espera — AWT)
 * 2. avgTurnaroundTime       (Tempo Médio de Execução/Retorno — ATT)
 * 3. avgCpuUtilization       (Utilização Média da CPU — %)
 * 4. avgUsefulEfficiency     (Eficiência Média por Núcleo — %)
 * 5. throughputPer1000Cycles (Taxa de Throughput Global — processos/1000 ciclos)
 */
struct GlobalMetrics {
    uint64_t makespan               = 0;
    uint32_t totalProcesses         = 0;
    uint32_t completedProcesses     = 0;
    uint32_t errorProcesses         = 0;
    uint64_t totalInstructions      = 0;
    double avgWaitingTime           = 0.0;
    double avgTurnaroundTime        = 0.0;
    double avgResponseTime          = 0.0;
    double avgCpuUtilization        = 0.0;
    double avgUsefulEfficiency      = 0.0;
    double throughputPer1000Cycles  = 0.0;
    double globalIPC                = 0.0;
    uint64_t totalContextSwitches   = 0;
    uint64_t totalMigrations        = 0;
    double jainFairness             = 0.0; ///< Índice de Justiça de Jain [0..1]
    MMUStats mmuStats{};
    double pageHitRatePct           = 0.0;
};

/**
 * ============================================================================
 * @brief Coletor e Calculador de Métricas Exatas (MetricsCollector)
 * ============================================================================
 */
class MetricsCollector {
public:
    /** Constrói o snapshot ProcessMetrics a partir do estado final de um PCB. */
    static ProcessMetrics collectProcess(const ProcessControlBlock& pcb);

    /** Constrói o snapshot CoreMetrics a partir do estado final de um Core. */
    static CoreMetrics collectCore(const Core& core, uint64_t makespan);

    /** Agrega as métricas globais (5 obrigatórias + complementares + MMU). */
    static GlobalMetrics collectGlobal(const std::vector<ProcessMetrics>& processes,
                                       const std::vector<CoreMetrics>& cores,
                                       const MMUStats& mmuStats,
                                       uint64_t makespan);

    /**
     * @brief Calcula o Índice de Justiça de Jain sobre a razão de desaceleração
     * normalizada (`x_i = cpuBusyCycles_i / turnaroundTime_i`) dos processos:
     *   J = (sum x_i)^2 / (P * sum x_i^2)  in (0, 1].
     */
    static double computeJainFairness(const std::vector<ProcessMetrics>& processes);
};

#endif // METRICS_COLLECTOR_HPP
