#include "metrics_collector.hpp"
#include <cmath>

ProcessMetrics MetricsCollector::collectProcess(const ProcessControlBlock& pcb) {
    ProcessMetrics pm;
    pm.pid                  = pcb.pid;
    pm.name                 = pcb.name;
    pm.priority             = pcb.priority;
    pm.estimatedBurst       = pcb.estimatedBurst;
    pm.arrivalCycle         = pcb.arrivalCycle;
    pm.firstRunCycle        = pcb.firstRunCycle;
    pm.completionCycle      = pcb.completionCycle;
    pm.waitingTime          = pcb.waitingCycles;
    pm.turnaroundTime       = (pcb.completionCycle >= pcb.arrivalCycle)
                                  ? (pcb.completionCycle - pcb.arrivalCycle)
                                  : 0;
    pm.responseTime         = (pcb.firstRunCycle >= 0)
                                  ? (pcb.firstRunCycle - static_cast<int64_t>(pcb.arrivalCycle))
                                  : -1;
    pm.cpuBusyCycles        = pcb.cpuBusyCycles;
    pm.memStallCycles       = pcb.memStallCycles;
    pm.ctxSwitchCycles      = pcb.ctxSwitchCycles;
    pm.contextSwitches      = pcb.contextSwitches;
    pm.migrations           = pcb.migrations;
    pm.instructionsExecuted = pcb.instructionsExecuted;
    pm.pageHits             = pcb.pageHits;
    pm.pageFaults           = pcb.pageFaults;
    pm.swapOuts             = pcb.swapOuts;
    pm.dirtyWriteBacks      = pcb.dirtyWriteBacks;
    pm.halted               = pcb.halted;
    pm.kernelError          = pcb.kernelError;
    pm.errorMessage         = pcb.errorMessage;
    pm.finalContext         = pcb.context;
    return pm;
}

CoreMetrics MetricsCollector::collectCore(const Core& core, uint64_t makespan) {
    CoreMetrics cm;
    cm.coreId               = core.getCoreId();
    cm.busyCycles           = core.getBusyCycles();
    cm.idleCycles           = core.getIdleCycles();
    cm.ctxSwitchCycles      = core.getCtxSwitchCycles();
    cm.memStallCycles       = core.getMemStallCycles();
    cm.instructionsExecuted = core.getInstructionsExecuted();
    cm.contextSwitches      = core.getContextSwitches();

    if (makespan > 0) {
        const double denom = static_cast<double>(makespan);
        const double active = static_cast<double>(
            cm.busyCycles + cm.memStallCycles + cm.ctxSwitchCycles);
        cm.utilizationPct      = (100.0 * active) / denom;
        cm.usefulEfficiencyPct = (100.0 * static_cast<double>(cm.busyCycles)) / denom;
        cm.ipc                 = static_cast<double>(cm.instructionsExecuted) / denom;
    } else {
        cm.utilizationPct      = 0.0;
        cm.usefulEfficiencyPct = 0.0;
        cm.ipc                 = 0.0;
    }

    return cm;
}

double MetricsCollector::computeJainFairness(const std::vector<ProcessMetrics>& processes) {
    double sumX  = 0.0;
    double sumX2 = 0.0;
    std::size_t validCount = 0;

    for (const auto& p : processes) {
        if (p.turnaroundTime > 0) {
            const double x = static_cast<double>(p.cpuBusyCycles) /
                             static_cast<double>(p.turnaroundTime);
            sumX  += x;
            sumX2 += x * x;
            ++validCount;
        }
    }

    if (validCount == 0 || sumX2 <= 0.0) {
        return 0.0;
    }

    return (sumX * sumX) / (static_cast<double>(validCount) * sumX2);
}

GlobalMetrics MetricsCollector::collectGlobal(const std::vector<ProcessMetrics>& processes,
                                              const std::vector<CoreMetrics>& cores,
                                              const MMUStats& mmuStats,
                                              uint64_t makespan) {
    GlobalMetrics gm;
    gm.makespan       = makespan;
    gm.totalProcesses = static_cast<uint32_t>(processes.size());
    gm.mmuStats       = mmuStats;
    gm.pageHitRatePct = mmuStats.hitRatePercent();

    double sumWaiting    = 0.0;
    double sumTurnaround = 0.0;
    double sumResponse   = 0.0;
    std::size_t responseCount = 0;
    uint64_t procContextSwitches = 0;

    for (const auto& p : processes) {
        if (p.halted && !p.kernelError) {
            gm.completedProcesses++;
        }
        if (p.kernelError) {
            gm.errorProcesses++;
        }
        gm.totalInstructions += p.instructionsExecuted;
        gm.totalMigrations   += p.migrations;
        procContextSwitches  += p.contextSwitches;
        sumWaiting           += static_cast<double>(p.waitingTime);
        sumTurnaround        += static_cast<double>(p.turnaroundTime);
        if (p.responseTime >= 0) {
            sumResponse += static_cast<double>(p.responseTime);
            ++responseCount;
        }
    }

    if (!processes.empty()) {
        const double numProcs = static_cast<double>(processes.size());
        gm.avgWaitingTime    = sumWaiting / numProcs;
        gm.avgTurnaroundTime = sumTurnaround / numProcs;
        gm.avgResponseTime   = (responseCount > 0)
                                   ? (sumResponse / static_cast<double>(responseCount))
                                   : 0.0;
    }

    if (!cores.empty()) {
        double sumUtil = 0.0;
        double sumEff  = 0.0;
        uint64_t coreContextSwitches = 0;
        for (const auto& c : cores) {
            sumUtil             += c.utilizationPct;
            sumEff              += c.usefulEfficiencyPct;
            coreContextSwitches += c.contextSwitches;
        }
        const double numCores = static_cast<double>(cores.size());
        gm.avgCpuUtilization    = sumUtil / numCores;
        gm.avgUsefulEfficiency  = sumEff / numCores;
        gm.totalContextSwitches = coreContextSwitches;
    } else {
        gm.totalContextSwitches = procContextSwitches;
    }

    if (makespan > 0) {
        const double denom = static_cast<double>(makespan);
        gm.throughputPer1000Cycles = (1000.0 * static_cast<double>(gm.totalProcesses)) / denom;
        gm.globalIPC               = static_cast<double>(gm.totalInstructions) / denom;
    }

    gm.jainFairness = computeJainFairness(processes);
    return gm;
}
