#include "reporter_csv.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <vector>

namespace {

bool ensureParentDir(const std::string& filePath) {
    std::filesystem::path p(filePath);
    std::filesystem::path parent = p.parent_path();
    if (parent.empty()) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    return !ec;
}

std::string formatHex16(uint16_t val) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "0x" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << val;
    return oss.str();
}

std::string escapeCSV(const std::string& field) {
    if (field.find_first_of(",\"\n\r") == std::string::npos) {
        return field;
    }
    std::string out = "\"";
    for (char c : field) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out += c;
        }
    }
    out += '"';
    return out;
}

void writeReportBody(std::ostream& out, const SimulationResult& result, bool includeRegisters) {
    out.imbue(std::locale::classic());
    const SimConfig& cfg = result.config;
    const GlobalMetrics& gm = result.globalMetrics;
    const uint64_t makespan = (result.makespan > 0) ? result.makespan : gm.makespan;

    out << "================================================================================\n";
    out << "  SIMULADOR MULTICORE & MEMORIA TANENBAUM — RELATORIO DE SIMULACAO\n";
    out << "================================================================================\n";
    out << "Configuracao:\n";
    out << "  Nucleos (cores)    : " << cfg.numCores << "\n";
    out << "  Escalonamento      : " << schedulingPolicyToString(cfg.schedPolicy)
        << " (" << executionModeToString(cfg.execMode) << ")\n";
    out << "  Quantum / CS Cost  : Q=" << cfg.quantum
        << " ciclos | Troca de contexto=" << cfg.contextSwitchCost << " ciclos\n";
    out << "  Aging (Prioridade) : " << (cfg.agingEnabled ? "ON" : "OFF")
        << " (intervalo=" << cfg.agingInterval << " ciclos)\n";
    out << "  Memoria (Tanenbaum): " << replacementPolicyToString(cfg.memPolicy)
        << " | Frames=" << cfg.numFrames
        << " | OffsetBits=" << cfg.offsetBits
        << " (Bloco=" << cfg.blockSize() << " palavras)\n";
    out << "  Custos Page Fault  : swap-in=" << cfg.pageFaultCost
        << " ciclos | dirty write-back=+" << cfg.writeBackCost << " ciclos\n";

    out << std::fixed << std::setprecision(4);
    out << "\nMetricas Globais (5 Obrigatorias + Complementares):\n";
    out << "  Processos          : " << gm.totalProcesses
        << " (concluidos=" << gm.completedProcesses
        << ", erros=" << gm.errorProcesses << ")\n";
    out << "  Makespan Total     : " << makespan << " ciclos\n";
    out << "  Instrucoes Totais  : " << gm.totalInstructions
        << " (IPC global=" << gm.globalIPC << ")\n";
    out << "  [1] Tempo Medio de Espera (AWT)      : " << gm.avgWaitingTime << " ciclos\n";
    out << "  [2] Tempo Medio de Retorno (ATT)     : " << gm.avgTurnaroundTime << " ciclos\n";
    out << "  [3] Utilizacao Media da CPU          : " << gm.avgCpuUtilization << " %\n";
    out << "  [4] Eficiencia Media por Nucleo      : " << gm.avgUsefulEfficiency << " %\n";
    out << "  [5] Throughput Global                : " << gm.throughputPer1000Cycles << " proc/1000 ciclos\n";
    out << "  Tempo Medio de Resposta              : " << gm.avgResponseTime << " ciclos\n";
    out << "  Trocas de Contexto / Migracoes       : " << gm.totalContextSwitches
        << " / " << gm.totalMigrations << "\n";
    out << "  Indice de Justica de Jain            : " << gm.jainFairness << "\n";

    const MMUStats& ms = result.mmuStats;
    out << "\nEstatisticas da MMU:\n";
    out << "  Leituras / Escritas                  : " << ms.totalReads << " / " << ms.totalWrites << "\n";
    out << "  Page Hits / Page Faults              : " << ms.pageHits << " / " << ms.pageFaults
        << " (Hit Rate=" << gm.pageHitRatePct << " %)\n";
    out << "  Swap-Outs / Dirty Write-Backs        : " << ms.swapOuts << " / " << ms.dirtyWriteBacks << "\n";
    out << "  Erros de Protecao                    : " << ms.protectionErrors << "\n";

    // Tabela por núcleo
    std::vector<CoreMetrics> sortedCores = result.cores;
    std::sort(sortedCores.begin(), sortedCores.end(),
              [](const CoreMetrics& a, const CoreMetrics& b) { return a.coreId < b.coreId; });

    out << "\nResumo por Nucleo:\n";
    out << "  Core |     Busy |     Idle |    Stall |   CtxSwC |    Insts |  CS |  Util(%) |   Eff(%) |    IPC\n";
    out << "  -----+----------+----------+----------+----------+----------+-----+----------+----------+-------\n";
    for (const auto& c : sortedCores) {
        out << "  " << std::setw(4) << c.coreId << " | "
            << std::setw(8) << c.busyCycles << " | "
            << std::setw(8) << c.idleCycles << " | "
            << std::setw(8) << c.memStallCycles << " | "
            << std::setw(8) << c.ctxSwitchCycles << " | "
            << std::setw(8) << c.instructionsExecuted << " | "
            << std::setw(3) << c.contextSwitches << " | "
            << std::setw(8) << std::setprecision(2) << c.utilizationPct << " | "
            << std::setw(8) << std::setprecision(2) << c.usefulEfficiencyPct << " | "
            << std::setw(6) << std::setprecision(3) << c.ipc << "\n";
    }
    out << std::setprecision(4);

    // Tabela por processo
    std::vector<ProcessMetrics> sortedProcs = result.processes;
    std::sort(sortedProcs.begin(), sortedProcs.end(),
              [](const ProcessMetrics& a, const ProcessMetrics& b) { return a.pid < b.pid; });

    out << "\nResumo por Processo:\n";
    out << "  PID | Pri | Burst |   Wait |   Turn |   Resp |   Busy |  Stall |  CSC | Faults | Status |  PC    | Nome\n";
    out << "  ----+-----+-------+--------+--------+--------+--------+--------+------+--------+--------+--------+--------------------------\n";
    for (const auto& p : sortedProcs) {
        const char* statusStr = (p.halted && !p.kernelError) ? "OK" : "ERROR";
        out << "  " << std::setw(3) << p.pid << " | "
            << std::setw(3) << p.priority << " | "
            << std::setw(5) << p.estimatedBurst << " | "
            << std::setw(6) << p.waitingTime << " | "
            << std::setw(6) << p.turnaroundTime << " | "
            << std::setw(6) << p.responseTime << " | "
            << std::setw(6) << p.cpuBusyCycles << " | "
            << std::setw(6) << p.memStallCycles << " | "
            << std::setw(4) << p.ctxSwitchCycles << " | "
            << std::setw(6) << p.pageFaults << " | "
            << std::setw(6) << statusStr << " | "
            << formatHex16(p.finalContext.PC) << " | "
            << p.name << "\n";

        if (includeRegisters) {
            out << "      Regs:";
            for (int r = 0; r < 8; ++r) {
                out << " R" << r << "=" << formatHex16(p.finalContext.R[r]);
            }
            out << " IR=" << formatHex16(p.finalContext.IR);
            if (!p.errorMessage.empty()) {
                out << " [ERR: " << p.errorMessage << "]";
            }
            out << "\n";
        }
    }

    if (cfg.selfCheckEnabled) {
        out << "\nSelf-Check (Multicore vs Baseline Single-Core original): "
            << (result.selfCheckPassed ? "PASSOU" : "FALHOU") << "\n";
        if (!result.selfCheckReport.empty()) {
            out << "  " << result.selfCheckReport << "\n";
        }
    }

    out << "================================================================================\n";
}

} // namespace

bool ReporterCSV::writeOutputDat(const std::string& filePath,
                                 const SimulationResult& result) {
    if (!ensureParentDir(filePath)) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio para: " << filePath << "\n";
        return false;
    }
    std::ofstream out(filePath, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[ReporterCSV] Falha ao abrir arquivo: " << filePath << "\n";
        return false;
    }
    writeReportBody(out, result, /*includeRegisters=*/true);
    return out.good();
}

bool ReporterCSV::writeSummaryCSV(const std::string& filePath,
                                  const SimulationResult& result,
                                  bool append) {
    if (!ensureParentDir(filePath)) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio para: " << filePath << "\n";
        return false;
    }

    bool writeHeader = true;
    if (append) {
        std::error_code ec;
        if (std::filesystem::exists(filePath, ec) &&
            std::filesystem::file_size(filePath, ec) > 0) {
            writeHeader = false;
        }
    }

    std::ios_base::openmode mode = std::ios::out | (append ? std::ios::app : std::ios::trunc);
    std::ofstream out(filePath, mode);
    if (!out.is_open()) {
        std::cerr << "[ReporterCSV] Falha ao abrir summary CSV: " << filePath << "\n";
        return false;
    }

    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(4);

    if (writeHeader) {
        out << "cores,policy,mode,quantum,aging_enabled,aging_interval,cs_cost,"
            << "mem_policy,frames,offset_bits,pf_cost,wb_cost,num_processes,"
            << "makespan,total_instructions,avg_waiting_time,avg_turnaround_time,"
            << "avg_response_time,avg_cpu_utilization,avg_useful_efficiency,"
            << "throughput_per_1000_cycles,global_ipc,total_context_switches,"
            << "total_migrations,page_hits,page_faults,page_hit_rate_pct,"
            << "swap_outs,dirty_writebacks,jain_fairness\n";
    }

    const SimConfig& cfg = result.config;
    const GlobalMetrics& gm = result.globalMetrics;
    const MMUStats& ms = result.mmuStats;
    const uint64_t makespan = (result.makespan > 0) ? result.makespan : gm.makespan;

    out << cfg.numCores << ','
        << schedulingPolicyToString(cfg.schedPolicy) << ','
        << executionModeToString(cfg.execMode) << ','
        << cfg.quantum << ','
        << (cfg.agingEnabled ? 1 : 0) << ','
        << cfg.agingInterval << ','
        << cfg.contextSwitchCost << ','
        << replacementPolicyToString(cfg.memPolicy) << ','
        << cfg.numFrames << ','
        << cfg.offsetBits << ','
        << cfg.pageFaultCost << ','
        << cfg.writeBackCost << ','
        << gm.totalProcesses << ','
        << makespan << ','
        << gm.totalInstructions << ','
        << gm.avgWaitingTime << ','
        << gm.avgTurnaroundTime << ','
        << gm.avgResponseTime << ','
        << gm.avgCpuUtilization << ','
        << gm.avgUsefulEfficiency << ','
        << gm.throughputPer1000Cycles << ','
        << gm.globalIPC << ','
        << gm.totalContextSwitches << ','
        << gm.totalMigrations << ','
        << ms.pageHits << ','
        << ms.pageFaults << ','
        << gm.pageHitRatePct << ','
        << ms.swapOuts << ','
        << ms.dirtyWriteBacks << ','
        << gm.jainFairness << '\n';

    return out.good();
}

bool ReporterCSV::writeProcessesCSV(const std::string& filePath,
                                    const SimulationResult& result) {
    if (!ensureParentDir(filePath)) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio para: " << filePath << "\n";
        return false;
    }

    std::ofstream out(filePath, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[ReporterCSV] Falha ao abrir processes CSV: " << filePath << "\n";
        return false;
    }

    out.imbue(std::locale::classic());
    out << "pid,name,priority,estimated_burst,arrival_cycle,first_run_cycle,"
        << "completion_cycle,waiting_time,turnaround_time,response_time,"
        << "cpu_busy_cycles,mem_stall_cycles,ctx_switch_cycles,"
        << "context_switches,migrations,instructions_executed,page_hits,"
        << "page_faults,swap_outs,dirty_writebacks,status,final_pc,"
        << "final_r0,final_r1,final_r2,final_r3,final_r4,final_r5,final_r6,final_r7\n";

    std::vector<ProcessMetrics> sorted = result.processes;
    std::sort(sorted.begin(), sorted.end(),
              [](const ProcessMetrics& a, const ProcessMetrics& b) { return a.pid < b.pid; });

    for (const auto& p : sorted) {
        const char* statusStr = (p.halted && !p.kernelError) ? "OK" : "ERROR";
        out << p.pid << ','
            << escapeCSV(p.name) << ','
            << p.priority << ','
            << p.estimatedBurst << ','
            << p.arrivalCycle << ','
            << p.firstRunCycle << ','
            << p.completionCycle << ','
            << p.waitingTime << ','
            << p.turnaroundTime << ','
            << p.responseTime << ','
            << p.cpuBusyCycles << ','
            << p.memStallCycles << ','
            << p.ctxSwitchCycles << ','
            << p.contextSwitches << ','
            << p.migrations << ','
            << p.instructionsExecuted << ','
            << p.pageHits << ','
            << p.pageFaults << ','
            << p.swapOuts << ','
            << p.dirtyWriteBacks << ','
            << statusStr << ','
            << formatHex16(p.finalContext.PC);
        // Registradores finais R0..R7 (permitem conferir o resultado funcional de cada job)
        for (size_t r = 0; r < RegisterBank::NUM_REGISTERS; ++r) {
            out << ',' << formatHex16(p.finalContext.R[r]);
        }
        out << '\n';
    }

    return out.good();
}

bool ReporterCSV::writeCoresCSV(const std::string& filePath,
                                const SimulationResult& result) {
    if (!ensureParentDir(filePath)) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio para: " << filePath << "\n";
        return false;
    }

    std::ofstream out(filePath, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[ReporterCSV] Falha ao abrir cores CSV: " << filePath << "\n";
        return false;
    }

    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(4);
    out << "core_id,busy_cycles,idle_cycles,ctx_switch_cycles,mem_stall_cycles,"
        << "instructions_executed,context_switches,utilization_pct,"
        << "useful_efficiency_pct,ipc\n";

    std::vector<CoreMetrics> sorted = result.cores;
    std::sort(sorted.begin(), sorted.end(),
              [](const CoreMetrics& a, const CoreMetrics& b) { return a.coreId < b.coreId; });

    for (const auto& c : sorted) {
        out << c.coreId << ','
            << c.busyCycles << ','
            << c.idleCycles << ','
            << c.ctxSwitchCycles << ','
            << c.memStallCycles << ','
            << c.instructionsExecuted << ','
            << c.contextSwitches << ','
            << c.utilizationPct << ','
            << c.usefulEfficiencyPct << ','
            << c.ipc << '\n';
    }

    return out.good();
}

bool ReporterCSV::writeTimelineCSV(const std::string& filePath,
                                   const SimulationResult& result) {
    if (!ensureParentDir(filePath)) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio para: " << filePath << "\n";
        return false;
    }

    std::ofstream out(filePath, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[ReporterCSV] Falha ao abrir timeline CSV: " << filePath << "\n";
        return false;
    }

    out.imbue(std::locale::classic());
    out << "cycle,core_id,pid,state\n";

    for (const auto& ev : result.timeline) {
        const int pidOut = (ev.state == CoreState::IDLE) ? -1 : ev.pid;
        out << ev.cycle << ','
            << ev.coreId << ','
            << pidOut << ','
            << coreStateToString(ev.state) << '\n';
    }

    return out.good();
}

bool ReporterCSV::exportAll(const std::string& outputDir,
                            const SimulationResult& result,
                            bool appendSummary) {
    const std::filesystem::path dir = outputDir.empty()
                                          ? std::filesystem::path("results/last_run")
                                          : std::filesystem::path(outputDir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        std::cerr << "[ReporterCSV] Falha ao criar diretorio de saida "
                  << dir.string() << ": " << ec.message() << "\n";
        return false;
    }

    bool ok = true;
    ok &= writeOutputDat((dir / "output.dat").string(), result);
    ok &= writeSummaryCSV((dir / "summary.csv").string(), result, appendSummary);
    ok &= writeProcessesCSV((dir / "processes.csv").string(), result);
    ok &= writeCoresCSV((dir / "cores.csv").string(), result);
    if (result.config.traceEnabled) {
        ok &= writeTimelineCSV((dir / "timeline.csv").string(), result);
    }
    return ok;
}

void ReporterCSV::printConsoleSummary(const SimulationResult& result,
                                      std::ostream& out) {
    writeReportBody(out, result, /*includeRegisters=*/false);
}
