/**
 * ============================================================================
 * @file test_multicore.cpp
 * @brief Suíte de Testes de Integração Ponta-a-Ponta do Simulador Multicore
 * ============================================================================
 * Valida a integração completa Kernel + Core + MMU + MetricsCollector + ReporterCSV:
 * 1. Conferência exata à mão das 5 métricas obrigatórias + invariantes de ciclo.
 * 2. Proibição de admissão dinâmica de processos durante/após execução.
 * 3. Determinismo bit-a-bit entre execuções independentes.
 * 4. Self-Check multicore + swap + preempção vs baseline single-core
 *    (3 jobs originais em matriz 2x4x2x3 + 4 jobs sintéticos multi-página).
 * 5. Validação de Aging anti-starvation em execução completa no Kernel.
 * 6. Validação dos exportadores ReporterCSV contra os cabeçalhos congelados.
 */

#include "core/kernel.hpp"
#include "core/sim_config.hpp"
#include "defines.hpp"
#include "metrics/metrics_collector.hpp"
#include "metrics/reporter_csv.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

int g_testsPassed = 0;

void failCheck(const char* expr, const char* file, int line, const std::string& msg) {
    std::cerr << "[FALHA] " << file << ":" << line << " -> (" << expr << ")";
    if (!msg.empty()) {
        std::cerr << " | " << msg;
    }
    std::cerr << "\n";
    std::exit(1);
}

#define CHECK(expr)                                                     \
    do {                                                                \
        if (!(expr)) {                                                  \
            failCheck(#expr, __FILE__, __LINE__, "");                   \
        }                                                               \
    } while (false)

#define CHECK_MSG(expr, msg)                                            \
    do {                                                                \
        if (!(expr)) {                                                  \
            failCheck(#expr, __FILE__, __LINE__, (msg));                \
        }                                                               \
    } while (false)

#define CHECK_NEAR(actual, expected, tol)                                         \
    do {                                                                          \
        const double a_ = static_cast<double>(actual);                            \
        const double e_ = static_cast<double>(expected);                          \
        if (std::fabs(a_ - e_) > (tol)) {                                         \
            std::ostringstream oss_;                                              \
            oss_ << "esperado=" << e_ << ", obtido=" << a_ << " (tol=" << (tol) << ")"; \
            failCheck(#actual " ~= " #expected, __FILE__, __LINE__, oss_.str());  \
        }                                                                         \
    } while (false)

// Constrói um job determinístico puramente ALU + HALT com exatas `totalInstructions` instruções.
// Cada instrução consome exatamente 1 ciclo de CPU (apenas fetch, sem LOAD/STORE).
JobData makePureAluJob(int id,
                       const std::string& name,
                       uint32_t totalInstructions,
                       int priority = DEFAULT_PRIORITY) {
    CHECK(totalInstructions >= 1u);
    JobData job;
    job.id               = id;
    job.nomeArquivo      = name;
    job.priority         = priority;
    job.estimatedBurst   = totalInstructions;
    job.hasExplicitBurst = true;

    for (uint32_t i = 0; i + 1u < totalInstructions; ++i) {
        job.instrucoes.push_back(0x2000); // ADD R0, R0, R0 (1 ciclo)
    }
    job.instrucoes.push_back(0xF000); // HALT (1 ciclo)
    return job;
}

// Constrói um job com laço de contagem regressiva (`iterations` iterações).
// .text: 0x00..0x05 (6 palavras); .data: 0x08=1, 0x09=iterations.
// Total de ciclos busy = 2 (LOAD) + 2 (LOAD) + iterations*(1+1+1) + 1 (BEQ) + 1 (HALT)
//                      = 6 + 3 * iterations.
JobData makeCountdownLoopJob(int id,
                             const std::string& name,
                             uint16_t iterations,
                             int priority) {
    JobData job;
    job.id               = id;
    job.nomeArquivo      = name;
    job.priority         = priority;
    job.estimatedBurst   = 6u + 3u * static_cast<uint32_t>(iterations);
    job.hasExplicitBurst = true;

    job.instrucoes = {
        0x1108, // 0x00: LOAD R1, [0x08]  (R1 = 1)
        0x1209, // 0x01: LOAD R2, [0x09]  (R2 = iterations)
        0x7205, // 0x02: BEQ  R2, R0, 0x05 (se R2 == R0 (0), salta para HALT em 0x05)
        0x4221, // 0x03: SUB  R2, R2, R1  (R2 = R2 - 1)
        0x8002, // 0x04: JUMP 0x002       (volta ao BEQ)
        0xF000  // 0x05: HALT
    };
    job.variaveis = {
        {0x0008, 0x0001},
        {0x0009, iterations}
    };
    return job;
}

// Constrói um job multi-página com laço que lê e escreve (STORE) em 3 páginas distintas
// de dados (blocos 2, 3 e 4: 0x20, 0x30, 0x40), além de código no bloco 0 (0x00..0x0F)
// e parâmetros no bloco 1 (0x11..0x14). Total: 5 páginas lógicas (3 páginas sujas!).
// Resultado esperado ao término:
//   mem[0x20] == R5 == iterations * stepA
//   mem[0x30] == R6 == iterations * stepB
//   mem[0x40] == R7 == iterations * (stepA + stepB)
//   R2 == 0
JobData makeMultiPageLoopJob(int id,
                             const std::string& name,
                             uint16_t iterations,
                             uint16_t stepA,
                             uint16_t stepB,
                             int priority = DEFAULT_PRIORITY) {
    JobData job;
    job.id               = id;
    job.nomeArquivo      = name;
    job.priority         = priority;
    job.estimatedBurst   = 8u + 16u * static_cast<uint32_t>(iterations);
    job.hasExplicitBurst = true;

    job.instrucoes = {
        0x1111, // 0x00: LOAD  R1, [0x11] (R1 = 1; R0 inicia zerado pelo hardware)
        0x1212, // 0x01: LOAD  R2, [0x12] (R2 = iterations)
        0x1313, // 0x02: LOAD  R3, [0x13] (R3 = stepA)
        0x1414, // 0x03: LOAD  R4, [0x14] (R4 = stepB)
        0x720F, // 0x04: BEQ   R2, R0, 0x0F (se R2 == 0, salta para HALT em 0x0F)
        0x1520, // 0x05: LOAD  R5, [0x20] (bloco lógico 2)
        0x2553, // 0x06: ADD   R5, R5, R3
        0x3520, // 0x07: STORE R5, [0x20] (suja bloco lógico 2)
        0x1630, // 0x08: LOAD  R6, [0x30] (bloco lógico 3)
        0x2664, // 0x09: ADD   R6, R6, R4
        0x3630, // 0x0A: STORE R6, [0x30] (suja bloco lógico 3)
        0x2756, // 0x0B: ADD   R7, R5, R6
        0x3740, // 0x0C: STORE R7, [0x40] (suja bloco lógico 4)
        0x4221, // 0x0D: SUB   R2, R2, R1
        0x8004, // 0x0E: JUMP  0x004
        0xF000  // 0x0F: HALT
    };
    job.variaveis = {
        {0x0011, 0x0001},
        {0x0012, iterations},
        {0x0013, stepA},
        {0x0014, stepB},
        {0x0020, 0x0000},
        {0x0030, 0x0000},
        {0x0040, 0x0000}
    };
    return job;
}

void verifyCycleInvariants(const SimulationResult& res, const std::string& ctx) {
    CHECK_MSG(res.makespan > 0u, ctx + ": makespan deve ser > 0");
    CHECK_MSG(!res.processes.empty(), ctx + ": processes nao pode estar vazio");
    CHECK_MSG(!res.cores.empty(), ctx + ": cores nao pode estar vazio");

    uint64_t maxCompletion = 0;
    for (const auto& pm : res.processes) {
        CHECK_MSG(pm.halted && !pm.kernelError,
                  ctx + ": processo " + pm.name + " falhou (" + pm.errorMessage + ")");
        const uint64_t sumProc =
            pm.waitingTime + pm.cpuBusyCycles + pm.memStallCycles + pm.ctxSwitchCycles;
        CHECK_MSG(pm.completionCycle == sumProc,
                  ctx + ": invariante de ciclo violado no PID " + std::to_string(pm.pid));
        CHECK_MSG(pm.turnaroundTime == pm.completionCycle - pm.arrivalCycle,
                  ctx + ": turnaroundTime inconsistente no PID " + std::to_string(pm.pid));
        if (pm.completionCycle > maxCompletion) {
            maxCompletion = pm.completionCycle;
        }
    }
    CHECK_MSG(res.makespan == maxCompletion, ctx + ": makespan != max(completionCycle)");

    for (const auto& cm : res.cores) {
        const uint64_t sumCore =
            cm.busyCycles + cm.idleCycles + cm.ctxSwitchCycles + cm.memStallCycles;
        CHECK_MSG(res.makespan == sumCore,
                  ctx + ": invariante de nucleo violado no core " + std::to_string(cm.coreId));
    }
}

size_t countCsvColumns(const std::string& line) {
    if (line.empty()) {
        return 0;
    }
    size_t count = 1;
    for (char c : line) {
        if (c == ',') {
            ++count;
        }
    }
    return count;
}

std::vector<std::string> readAllLines(const fs::path& filePath) {
    std::ifstream in(filePath);
    CHECK_MSG(in.is_open(), "Nao foi possivel abrir arquivo: " + filePath.string());
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

// ============================================================================
// 1. Conferência Exata à Mão das 5 Métricas Obrigatórias + Invariantes
// ============================================================================
void testHandVerifiedMetricsZeroPageFaultCost() {
    // 3 jobs puramente ALU+HALT com durações exatas: 4, 6 e 8 ciclos.
    // cores = 2, FCFS, NON_PREEMPTIVE, frames = 64, pfCost = 0, wbCost = 0, csCost = 4.
    //
    // Traço exato ciclo a ciclo:
    //   t=1..4 : Core 0 roda P1 (carga fria, cs=0, busy=4) -> P1 termina em t=4 (W=0, T=4)
    //   t=1..6 : Core 1 roda P2 (carga fria, cs=0, busy=6) -> P2 termina em t=6 (W=0, T=6)
    //   t=1..4 : P3 aguarda em READY -> W_3 = 4
    //   t=5..8 : Core 0 faz CONTEXT_SWITCH para P3 (cs=4)
    //   t=9..16: Core 0 roda P3 (busy=8) -> P3 termina em t=16 (W=4, CS=4, Busy=8, T=16)
    //   t=7..16: Core 1 fica IDLE (idle=10)
    //
    // Makespan = 16
    //   AWT = (0 + 0 + 4) / 3 = 4/3
    //   ATT = (4 + 6 + 16) / 3 = 26/3
    //   Core 0: busy=12, cs=4, stall=0, idle=0  -> util=100.0%, usefulEff=75.0%
    //   Core 1: busy=6,  cs=0, stall=0, idle=10 -> util=37.5%,  usefulEff=37.5%
    //   avgCpuUtilization   = (100.0 + 37.5) / 2 = 68.75%
    //   avgUsefulEfficiency = (75.0 + 37.5) / 2  = 56.25%
    //   throughputPer1000   = (3 / 16) * 1000    = 187.5
    SimConfig cfg;
    cfg.numCores          = 2;
    cfg.schedPolicy       = SchedulingPolicy::FCFS;
    cfg.execMode          = ExecutionMode::NON_PREEMPTIVE;
    cfg.contextSwitchCost = 4;
    cfg.memPolicy         = ReplacementPolicyType::LRU;
    cfg.numFrames         = 64;
    cfg.pageFaultCost     = 0;
    cfg.writeBackCost     = 0;
    cfg.selfCheckEnabled  = false;

    std::vector<JobData> jobs = {
        makePureAluJob(1, "alu_4", 4),
        makePureAluJob(2, "alu_6", 6),
        makePureAluJob(3, "alu_8", 8)
    };

    Kernel kernel(cfg);
    CHECK(kernel.loadBatchFromJobs(jobs));
    SimulationResult res = kernel.run();

    verifyCycleInvariants(res, "hand_pf0");
    CHECK(res.makespan == 16u);
    CHECK(res.processes.size() == 3u);
    CHECK(res.cores.size() == 2u);

    // Por processo
    CHECK(res.processes[0].waitingTime == 0u);
    CHECK(res.processes[0].turnaroundTime == 4u);
    CHECK(res.processes[0].cpuBusyCycles == 4u);
    CHECK(res.processes[0].ctxSwitchCycles == 0u);
    CHECK(res.processes[0].memStallCycles == 0u);

    CHECK(res.processes[1].waitingTime == 0u);
    CHECK(res.processes[1].turnaroundTime == 6u);
    CHECK(res.processes[1].cpuBusyCycles == 6u);
    CHECK(res.processes[1].ctxSwitchCycles == 0u);
    CHECK(res.processes[1].memStallCycles == 0u);

    CHECK(res.processes[2].waitingTime == 4u);
    CHECK(res.processes[2].turnaroundTime == 16u);
    CHECK(res.processes[2].cpuBusyCycles == 8u);
    CHECK(res.processes[2].ctxSwitchCycles == 4u);
    CHECK(res.processes[2].memStallCycles == 0u);

    // Por núcleo
    CHECK(res.cores[0].busyCycles == 12u);
    CHECK(res.cores[0].ctxSwitchCycles == 4u);
    CHECK(res.cores[0].idleCycles == 0u);
    CHECK(res.cores[0].memStallCycles == 0u);
    CHECK_NEAR(res.cores[0].utilizationPct, 100.0, 1e-6);
    CHECK_NEAR(res.cores[0].usefulEfficiencyPct, 75.0, 1e-6);

    CHECK(res.cores[1].busyCycles == 6u);
    CHECK(res.cores[1].ctxSwitchCycles == 0u);
    CHECK(res.cores[1].idleCycles == 10u);
    CHECK(res.cores[1].memStallCycles == 0u);
    CHECK_NEAR(res.cores[1].utilizationPct, 37.5, 1e-6);
    CHECK_NEAR(res.cores[1].usefulEfficiencyPct, 37.5, 1e-6);

    // 5 métricas globais obrigatórias
    CHECK_NEAR(res.globalMetrics.avgWaitingTime, 4.0 / 3.0, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgTurnaroundTime, 26.0 / 3.0, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgCpuUtilization, 68.75, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgUsefulEfficiency, 56.25, 1e-6);
    CHECK_NEAR(res.globalMetrics.throughputPer1000Cycles, 187.5, 1e-6);
    CHECK_NEAR(res.globalMetrics.globalIPC, 18.0 / 16.0, 1e-6);

    ++g_testsPassed;
    std::cout << "[OK] testHandVerifiedMetricsZeroPageFaultCost\n";
}

void testHandVerifiedMetricsWithPageFaultCost() {
    // Mesmos 3 jobs (4, 6, 8 instruções em bloco lógico 0) com pfCost = 20 e csCost = 4:
    // Cada job sofre exatamente 1 page fault frio na busca da 1ª instrução (+20 ciclos MEM_STALL):
    //   P1 (Core 0): stall=20, busy=4, W=0,  CS=0 -> fim em t=24
    //   P2 (Core 1): stall=20, busy=6, W=0,  CS=0 -> fim em t=26
    //   P3 (Core 0): W=24, CS=4, stall=20, busy=8 -> fim em t=56
    //   Makespan = 56
    //   Core 0: busy=12, cs=4, stall=40, idle=0  -> util=56/56=100%, eff=12/56*100
    //   Core 1: busy=6,  cs=0, stall=20, idle=30 -> util=26/56*100,  eff=6/56*100
    //   AWT = (0 + 0 + 24) / 3 = 8.0
    //   ATT = (24 + 26 + 56) / 3 = 106/3
    //   avgCpuUtilization   = (100.0 + (26.0/56.0)*100.0) / 2.0
    //   avgUsefulEfficiency = ((12.0/56.0)*100.0 + (6.0/56.0)*100.0) / 2.0 = 900.0/56.0
    //   throughputPer1000   = (3.0 / 56.0) * 1000.0
    SimConfig cfg;
    cfg.numCores          = 2;
    cfg.schedPolicy       = SchedulingPolicy::FCFS;
    cfg.execMode          = ExecutionMode::NON_PREEMPTIVE;
    cfg.contextSwitchCost = 4;
    cfg.memPolicy         = ReplacementPolicyType::LRU;
    cfg.numFrames         = 64;
    cfg.pageFaultCost     = 20;
    cfg.writeBackCost     = 20;

    std::vector<JobData> jobs = {
        makePureAluJob(1, "alu_4", 4),
        makePureAluJob(2, "alu_6", 6),
        makePureAluJob(3, "alu_8", 8)
    };

    Kernel kernel(cfg);
    CHECK(kernel.loadBatchFromJobs(jobs));
    SimulationResult res = kernel.run();

    verifyCycleInvariants(res, "hand_pf20");
    CHECK(res.makespan == 56u);

    CHECK(res.processes[0].waitingTime == 0u);
    CHECK(res.processes[0].turnaroundTime == 24u);
    CHECK(res.processes[0].memStallCycles == 20u);
    CHECK(res.processes[0].pageFaults == 1u);

    CHECK(res.processes[1].waitingTime == 0u);
    CHECK(res.processes[1].turnaroundTime == 26u);
    CHECK(res.processes[1].memStallCycles == 20u);
    CHECK(res.processes[1].pageFaults == 1u);

    CHECK(res.processes[2].waitingTime == 24u);
    CHECK(res.processes[2].turnaroundTime == 56u);
    CHECK(res.processes[2].ctxSwitchCycles == 4u);
    CHECK(res.processes[2].memStallCycles == 20u);
    CHECK(res.processes[2].pageFaults == 1u);

    const double expectedUtil = (100.0 + (26.0 * 100.0) / 56.0) / 2.0;
    const double expectedEff  = (900.0) / 56.0;

    CHECK_NEAR(res.globalMetrics.avgWaitingTime, 8.0, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgTurnaroundTime, 106.0 / 3.0, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgCpuUtilization, expectedUtil, 1e-6);
    CHECK_NEAR(res.globalMetrics.avgUsefulEfficiency, expectedEff, 1e-6);
    CHECK_NEAR(res.globalMetrics.throughputPer1000Cycles, 3000.0 / 56.0, 1e-6);

    ++g_testsPassed;
    std::cout << "[OK] testHandVerifiedMetricsWithPageFaultCost\n";
}

// ============================================================================
// 2. Proibição de Admissão Dinâmica de Processos Durante/Após Execução
// ============================================================================
void testNoDynamicAdmissionAfterRun() {
    SimConfig cfg;
    cfg.numCores = 2;
    cfg.numFrames = 64;

    std::vector<JobData> initialBatch = {
        makePureAluJob(1, "job_a", 5),
        makePureAluJob(2, "job_b", 5)
    };

    Kernel kernel(cfg);
    CHECK(kernel.loadBatchFromJobs(initialBatch));
    SimulationResult res = kernel.run();
    CHECK(res.processes.size() == 2u);

    std::vector<JobData> extraBatch = {
        makePureAluJob(3, "job_late", 3)
    };
    CHECK_MSG(!kernel.loadBatchFromJobs(extraBatch),
              "loadBatchFromJobs deve retornar false apos kernel.run()");
    CHECK_MSG(!kernel.loadBatch({"tests/job1_soma.txt"}),
              "loadBatch deve retornar false apos kernel.run()");
    CHECK(kernel.getPCBs().size() == 2u);

    ++g_testsPassed;
    std::cout << "[OK] testNoDynamicAdmissionAfterRun\n";
}

// ============================================================================
// 3. Determinismo Absoluto (Igualdade Bit-a-Bit entre Execuções Independentes)
// ============================================================================
void testAbsoluteDeterminism() {
    SimConfig cfg;
    cfg.numCores          = 4;
    cfg.schedPolicy       = SchedulingPolicy::RR;
    cfg.execMode          = ExecutionMode::PREEMPTIVE;
    cfg.quantum           = 5;
    cfg.contextSwitchCost = 4;
    cfg.memPolicy         = ReplacementPolicyType::LRU;
    cfg.numFrames         = 4;
    cfg.pageFaultCost     = 20;
    cfg.writeBackCost     = 20;
    cfg.traceEnabled      = true;

    std::vector<JobData> jobs = {
        makeMultiPageLoopJob(1, "mp_1", 5, 3, 7, 1),
        makeMultiPageLoopJob(2, "mp_2", 6, 4, 9, 2),
        makeMultiPageLoopJob(3, "mp_3", 4, 11, 2, 3),
        makeMultiPageLoopJob(4, "mp_4", 7, 5, 6, 4),
        makeCountdownLoopJob(5, "cd_5", 10, 2)
    };

    Kernel k1(cfg);
    CHECK(k1.loadBatchFromJobs(jobs));
    SimulationResult r1 = k1.run();

    Kernel k2(cfg);
    CHECK(k2.loadBatchFromJobs(jobs));
    SimulationResult r2 = k2.run();

    verifyCycleInvariants(r1, "determinism_r1");
    verifyCycleInvariants(r2, "determinism_r2");

    CHECK(r1.makespan == r2.makespan);
    CHECK(r1.processes.size() == r2.processes.size());
    for (size_t i = 0; i < r1.processes.size(); ++i) {
        const auto& a = r1.processes[i];
        const auto& b = r2.processes[i];
        CHECK(a.pid == b.pid);
        CHECK(a.firstRunCycle == b.firstRunCycle);
        CHECK(a.completionCycle == b.completionCycle);
        CHECK(a.waitingTime == b.waitingTime);
        CHECK(a.turnaroundTime == b.turnaroundTime);
        CHECK(a.responseTime == b.responseTime);
        CHECK(a.cpuBusyCycles == b.cpuBusyCycles);
        CHECK(a.memStallCycles == b.memStallCycles);
        CHECK(a.ctxSwitchCycles == b.ctxSwitchCycles);
        CHECK(a.contextSwitches == b.contextSwitches);
        CHECK(a.migrations == b.migrations);
        CHECK(a.instructionsExecuted == b.instructionsExecuted);
        CHECK(a.pageHits == b.pageHits);
        CHECK(a.pageFaults == b.pageFaults);
        CHECK(a.swapOuts == b.swapOuts);
        CHECK(a.dirtyWriteBacks == b.dirtyWriteBacks);
        CHECK(a.halted == b.halted);
        CHECK(a.kernelError == b.kernelError);
        CHECK(a.finalContext.PC == b.finalContext.PC);
        CHECK(a.finalContext.IR == b.finalContext.IR);
        for (int r = 0; r < 8; ++r) {
            CHECK(a.finalContext.R[r] == b.finalContext.R[r]);
        }
    }

    CHECK(r1.cores.size() == r2.cores.size());
    for (size_t i = 0; i < r1.cores.size(); ++i) {
        const auto& a = r1.cores[i];
        const auto& b = r2.cores[i];
        CHECK(a.coreId == b.coreId);
        CHECK(a.busyCycles == b.busyCycles);
        CHECK(a.idleCycles == b.idleCycles);
        CHECK(a.ctxSwitchCycles == b.ctxSwitchCycles);
        CHECK(a.memStallCycles == b.memStallCycles);
        CHECK(a.instructionsExecuted == b.instructionsExecuted);
        CHECK(a.contextSwitches == b.contextSwitches);
    }

    CHECK(r1.mmuStats.totalReads == r2.mmuStats.totalReads);
    CHECK(r1.mmuStats.totalWrites == r2.mmuStats.totalWrites);
    CHECK(r1.mmuStats.pageHits == r2.mmuStats.pageHits);
    CHECK(r1.mmuStats.pageFaults == r2.mmuStats.pageFaults);
    CHECK(r1.mmuStats.swapOuts == r2.mmuStats.swapOuts);
    CHECK(r1.mmuStats.dirtyWriteBacks == r2.mmuStats.dirtyWriteBacks);
    CHECK(r1.mmuStats.protectionErrors == r2.mmuStats.protectionErrors);

    CHECK(r1.timeline.size() == r2.timeline.size());
    CHECK(r1.timeline.size() == r1.makespan * static_cast<uint64_t>(cfg.numCores));
    for (size_t i = 0; i < r1.timeline.size(); ++i) {
        CHECK(r1.timeline[i].cycle == r2.timeline[i].cycle);
        CHECK(r1.timeline[i].coreId == r2.timeline[i].coreId);
        CHECK(r1.timeline[i].pid == r2.timeline[i].pid);
        CHECK(r1.timeline[i].state == r2.timeline[i].state);
    }

    ++g_testsPassed;
    std::cout << "[OK] testAbsoluteDeterminism\n";
}

// ============================================================================
// 4. Self-Check Multicore + Swap + Preempção vs Baseline Single-Core
// ============================================================================
void checkBaselineThreeJobsResults(const Kernel& kernel,
                                   const SimulationResult& res,
                                   const std::string& label) {
    CHECK_MSG(res.selfCheckPassed, label + ": selfCheck falhou -> " + res.selfCheckReport);
    CHECK(res.processes.size() == 3u);

    // Job 1 (PID 1): R2 = 0x000C (12), mem[0x0C] = 12
    CHECK(res.processes[0].finalContext.R[2] == 0x000Cu);
    CHECK(kernel.getMMU().readLogicalDirect(1, 0x000C) == 12u);

    // Job 2 (PID 2): R2 = 0x000C (12), R3 = 0x0000 (0), mem[0x0F] = 12
    CHECK(res.processes[1].finalContext.R[2] == 0x000Cu);
    CHECK(res.processes[1].finalContext.R[3] == 0x0000u);
    CHECK(kernel.getMMU().readLogicalDirect(2, 0x000F) == 12u);

    // Job 3 (PID 3): R3 = 0x0000 (0), mem[0x0C] = 0
    CHECK(res.processes[2].finalContext.R[3] == 0x0000u);
    CHECK(kernel.getMMU().readLogicalDirect(3, 0x000C) == 0u);
}

void testBaselineRegressionAndFullMatrixSelfCheck() {
    const std::vector<std::string> baselineFiles = {
        "tests/job1_soma.txt",
        "tests/job2_vetor.txt",
        "tests/job3_loop.txt"
    };

    // 4A. Referência single-core (cores=1, FCFS, NON_PREEMPTIVE, frames=64)
    {
        SimConfig refCfg;
        refCfg.numCores         = 1;
        refCfg.schedPolicy      = SchedulingPolicy::FCFS;
        refCfg.execMode         = ExecutionMode::NON_PREEMPTIVE;
        refCfg.numFrames        = 64;
        refCfg.memPolicy        = ReplacementPolicyType::LRU;
        refCfg.selfCheckEnabled = true;

        Kernel refKernel(refCfg);
        CHECK_MSG(refKernel.loadBatch(baselineFiles),
                  "Falha ao carregar os 3 jobs originais do baseline");
        SimulationResult refRes = refKernel.run();

        verifyCycleInvariants(refRes, "baseline_ref_1core");
        checkBaselineThreeJobsResults(refKernel, refRes, "baseline_ref_1core");
        CHECK(refRes.processes[0].finalContext.PC == 0x0005u);
        CHECK(refRes.processes[1].finalContext.PC == 0x0006u);
        CHECK(refRes.processes[2].finalContext.PC == 0x0009u);
    }

    // 4B. Matriz completa sob pressão de memória (frames=2, Q=3):
    //     cores {2, 4} x 4 políticas x 2 modos x 3 políticas de memória = 48 cenários
    const std::vector<uint32_t> coreCounts = {2u, 4u};
    const std::vector<SchedulingPolicy> schedPolicies = {
        SchedulingPolicy::FCFS,
        SchedulingPolicy::SJN,
        SchedulingPolicy::RR,
        SchedulingPolicy::PRIORITY
    };
    const std::vector<ExecutionMode> execModes = {
        ExecutionMode::NON_PREEMPTIVE,
        ExecutionMode::PREEMPTIVE
    };
    const std::vector<ReplacementPolicyType> memPolicies = {
        ReplacementPolicyType::FIFO,
        ReplacementPolicyType::LRU,
        ReplacementPolicyType::CLOCK
    };

    int scenariosChecked = 0;
    for (uint32_t numCores : coreCounts) {
        for (SchedulingPolicy sp : schedPolicies) {
            for (ExecutionMode em : execModes) {
                for (ReplacementPolicyType mp : memPolicies) {
                    SimConfig cfg;
                    cfg.numCores          = numCores;
                    cfg.schedPolicy       = sp;
                    cfg.execMode          = em;
                    cfg.quantum           = 3;
                    cfg.agingEnabled      = true;
                    cfg.agingInterval     = 10;
                    cfg.contextSwitchCost = 4;
                    cfg.memPolicy         = mp;
                    cfg.numFrames         = 2;
                    cfg.pageFaultCost     = 20;
                    cfg.writeBackCost     = 20;
                    cfg.selfCheckEnabled  = true;

                    std::ostringstream tag;
                    tag << "c" << numCores << "_" << schedulingPolicyToString(sp)
                        << "_" << executionModeToString(em)
                        << "_" << replacementPolicyToString(mp);

                    Kernel kernel(cfg);
                    CHECK(kernel.loadBatch(baselineFiles));
                    SimulationResult res = kernel.run();

                    verifyCycleInvariants(res, tag.str());
                    checkBaselineThreeJobsResults(kernel, res, tag.str());
                    ++scenariosChecked;
                }
            }
        }
    }
    CHECK(scenariosChecked == 48);

    ++g_testsPassed;
    std::cout << "[OK] testBaselineRegressionAndFullMatrixSelfCheck (48 cenarios)\n";
}

void testSyntheticMultiPageSevereMemoryPressure() {
    struct JobSpec {
        uint16_t iterations;
        uint16_t stepA;
        uint16_t stepB;
        int priority;
    };
    const std::vector<JobSpec> specs = {
        {5, 3, 7, 1},
        {6, 4, 9, 2},
        {4, 11, 2, 3},
        {7, 5, 6, 4}
    };

    std::vector<JobData> jobs;
    for (size_t i = 0; i < specs.size(); ++i) {
        jobs.push_back(makeMultiPageLoopJob(
            static_cast<int>(i + 1),
            "multipage_" + std::to_string(i + 1),
            specs[i].iterations,
            specs[i].stepA,
            specs[i].stepB,
            specs[i].priority));
    }

    const std::vector<ReplacementPolicyType> memPolicies = {
        ReplacementPolicyType::FIFO,
        ReplacementPolicyType::LRU,
        ReplacementPolicyType::CLOCK
    };

    // 4 jobs x 5 páginas cada (20 páginas ativas, 12 páginas sujas) disputando apenas 4 frames!
    for (ReplacementPolicyType mp : memPolicies) {
        SimConfig cfg;
        cfg.numCores          = 4;
        cfg.schedPolicy       = SchedulingPolicy::RR;
        cfg.execMode          = ExecutionMode::PREEMPTIVE;
        cfg.quantum           = 4;
        cfg.contextSwitchCost = 4;
        cfg.memPolicy         = mp;
        cfg.numFrames         = 4;
        cfg.pageFaultCost     = 20;
        cfg.writeBackCost     = 20;
        cfg.selfCheckEnabled  = true;

        const std::string tag = std::string("multipage_pressure_") + replacementPolicyToString(mp);

        Kernel kernel(cfg);
        CHECK(kernel.loadBatchFromJobs(jobs));
        SimulationResult res = kernel.run();

        verifyCycleInvariants(res, tag);
        CHECK_MSG(res.selfCheckPassed, tag + ": selfCheck falhou -> " + res.selfCheckReport);
        CHECK_MSG(res.mmuStats.swapOuts > 0u, tag + ": esperado swapOuts > 0 sob pressao severa");
        CHECK_MSG(res.mmuStats.dirtyWriteBacks > 0u,
                  tag + ": esperado dirtyWriteBacks > 0 sob pressao severa");

        for (size_t i = 0; i < specs.size(); ++i) {
            const int pid = static_cast<int>(i + 1);
            const uint16_t expA = static_cast<uint16_t>(specs[i].iterations * specs[i].stepA);
            const uint16_t expB = static_cast<uint16_t>(specs[i].iterations * specs[i].stepB);
            const uint16_t expS = static_cast<uint16_t>(expA + expB);

            const auto& pm = res.processes[i];
            CHECK(pm.finalContext.R[2] == 0u);
            CHECK(pm.finalContext.R[5] == expA);
            CHECK(pm.finalContext.R[6] == expB);
            CHECK(pm.finalContext.R[7] == expS);

            CHECK(kernel.getMMU().readLogicalDirect(pid, 0x0020) == expA);
            CHECK(kernel.getMMU().readLogicalDirect(pid, 0x0030) == expB);
            CHECK(kernel.getMMU().readLogicalDirect(pid, 0x0040) == expS);
        }
    }

    ++g_testsPassed;
    std::cout << "[OK] testSyntheticMultiPageSevereMemoryPressure (FIFO/LRU/CLOCK)\n";
}

// ============================================================================
// 5. Validação de Aging (Anti-Starvation) em Execução Completa no Kernel
// ============================================================================
void testKernelAgingPreventsStarvation() {
    // 2 jobs longos de prioridade 1 (~186 ciclos busy cada) + 1 job curto de prioridade 5.
    std::vector<JobData> jobs = {
        makeCountdownLoopJob(1, "high_long_1", 60, 1),
        makeCountdownLoopJob(2, "high_long_2", 60, 1),
        makePureAluJob(3, "low_short_5", 5, 5)
    };

    SimConfig baseCfg;
    baseCfg.numCores          = 1;
    baseCfg.schedPolicy       = SchedulingPolicy::PRIORITY;
    baseCfg.execMode          = ExecutionMode::PREEMPTIVE;
    baseCfg.quantum           = 10;
    baseCfg.agingInterval     = 15;
    baseCfg.contextSwitchCost = 4;
    baseCfg.numFrames         = 64;
    baseCfg.pageFaultCost     = 0;
    baseCfg.writeBackCost     = 0;

    // Cenário A: agingEnabled = true
    SimConfig cfgAging = baseCfg;
    cfgAging.agingEnabled = true;
    Kernel kAging(cfgAging);
    CHECK(kAging.loadBatchFromJobs(jobs));
    SimulationResult resAging = kAging.run();
    verifyCycleInvariants(resAging, "kernel_aging_on");

    // Cenário B: agingEnabled = false (--no-aging)
    SimConfig cfgNoAging = baseCfg;
    cfgNoAging.agingEnabled = false;
    Kernel kNoAging(cfgNoAging);
    CHECK(kNoAging.loadBatchFromJobs(jobs));
    SimulationResult resNoAging = kNoAging.run();
    verifyCycleInvariants(resNoAging, "kernel_aging_off");

    const auto& lowAging   = resAging.processes[2];
    const auto& high1Aging = resAging.processes[0];
    const auto& high2Aging = resAging.processes[1];

    const auto& lowNoAging   = resNoAging.processes[2];
    const auto& high1NoAging = resNoAging.processes[0];
    const auto& high2NoAging = resNoAging.processes[1];

    CHECK(lowAging.firstRunCycle >= 0);
    CHECK(lowNoAging.firstRunCycle >= 0);

    // Com aging: o job de prioridade 5 executa ANTES de os jobs de prioridade 1 terminarem!
    const uint64_t maxHighEndAging =
        (high1Aging.completionCycle > high2Aging.completionCycle)
            ? high1Aging.completionCycle
            : high2Aging.completionCycle;
    CHECK_MSG(static_cast<uint64_t>(lowAging.firstRunCycle) < maxHighEndAging,
              "Com aging=true, job prio 5 deve iniciar antes do fim de todos os de prio 1");

    // Sem aging: o job de prioridade 5 espera TODOS os jobs de prioridade 1 terminarem!
    const uint64_t maxHighEndNoAging =
        (high1NoAging.completionCycle > high2NoAging.completionCycle)
            ? high1NoAging.completionCycle
            : high2NoAging.completionCycle;
    CHECK_MSG(static_cast<uint64_t>(lowNoAging.firstRunCycle) > maxHighEndNoAging,
              "Com aging=false, job prio 5 deve esperar todos os de prio 1 terminarem");

    // Comparação direta entre os dois modos
    CHECK_MSG(lowAging.firstRunCycle < lowNoAging.firstRunCycle,
              "firstRunCycle com aging deve ser estritamente menor do que sem aging");
    CHECK_MSG(lowAging.waitingTime < lowNoAging.waitingTime,
              "waitingTime com aging deve ser estritamente menor do que sem aging");

    ++g_testsPassed;
    std::cout << "[OK] testKernelAgingPreventsStarvation\n";
}

// ============================================================================
// 6. Validação dos Exportadores CSV (ReporterCSV) contra docs/interfaces.md
// ============================================================================
void testReporterCSVExportsExactSchemas() {
    const fs::path tempDir = "/tmp/test_multicore_csv";
    std::error_code ec;
    fs::remove_all(tempDir, ec);

    SimConfig cfg;
    cfg.numCores          = 2;
    cfg.schedPolicy       = SchedulingPolicy::RR;
    cfg.execMode          = ExecutionMode::PREEMPTIVE;
    cfg.quantum           = 5;
    cfg.contextSwitchCost = 4;
    cfg.memPolicy         = ReplacementPolicyType::CLOCK;
    cfg.numFrames         = 16;
    cfg.pageFaultCost     = 20;
    cfg.writeBackCost     = 20;
    cfg.traceEnabled      = true;

    std::vector<JobData> jobs = {
        makePureAluJob(1, "csv_job1", 6, 1),
        makePureAluJob(2, "csv_job2", 8, 2),
        makePureAluJob(3, "csv_job3", 10, 3)
    };

    Kernel kernel(cfg);
    CHECK(kernel.loadBatchFromJobs(jobs));
    SimulationResult res = kernel.run();
    verifyCycleInvariants(res, "reporter_csv");

    CHECK(ReporterCSV::exportAll(tempDir.string(), res, /*appendSummary=*/false));

    const fs::path outputDatPath = tempDir / "output.dat";
    const fs::path summaryPath   = tempDir / "summary.csv";
    const fs::path processesPath = tempDir / "processes.csv";
    const fs::path coresPath     = tempDir / "cores.csv";
    const fs::path timelinePath  = tempDir / "timeline.csv";

    CHECK(fs::exists(outputDatPath) && fs::file_size(outputDatPath) > 0u);
    CHECK(fs::exists(summaryPath));
    CHECK(fs::exists(processesPath));
    CHECK(fs::exists(coresPath));
    CHECK(fs::exists(timelinePath));

    // Cabeçalhos exatos congelados em docs/interfaces.md
    const std::string expectedSummaryHeader =
        "cores,policy,mode,quantum,aging_enabled,aging_interval,cs_cost,"
        "mem_policy,frames,offset_bits,pf_cost,wb_cost,num_processes,makespan,"
        "total_instructions,avg_waiting_time,avg_turnaround_time,avg_response_time,"
        "avg_cpu_utilization,avg_useful_efficiency,throughput_per_1000_cycles,"
        "global_ipc,total_context_switches,total_migrations,page_hits,page_faults,"
        "page_hit_rate_pct,swap_outs,dirty_writebacks,jain_fairness";

    const std::string expectedProcessesHeader =
        "pid,name,priority,estimated_burst,arrival_cycle,first_run_cycle,"
        "completion_cycle,waiting_time,turnaround_time,response_time,"
        "cpu_busy_cycles,mem_stall_cycles,ctx_switch_cycles,context_switches,"
        "migrations,instructions_executed,page_hits,page_faults,swap_outs,"
        "dirty_writebacks,status,final_pc,"
        "final_r0,final_r1,final_r2,final_r3,final_r4,final_r5,final_r6,final_r7";

    const std::string expectedCoresHeader =
        "core_id,busy_cycles,idle_cycles,ctx_switch_cycles,mem_stall_cycles,"
        "instructions_executed,context_switches,utilization_pct,"
        "useful_efficiency_pct,ipc";

    const std::string expectedTimelineHeader =
        "cycle,core_id,pid,state";

    // summary.csv (30 colunas)
    {
        auto lines = readAllLines(summaryPath);
        CHECK(lines.size() == 2u);
        CHECK_MSG(lines[0] == expectedSummaryHeader, "Cabecalho de summary.csv divergente");
        CHECK(countCsvColumns(lines[0]) == 30u);
        CHECK(countCsvColumns(lines[1]) == 30u);

        // Valida append = true sem duplicar cabeçalho
        CHECK(ReporterCSV::writeSummaryCSV(summaryPath.string(), res, /*append=*/true));
        auto appendedLines = readAllLines(summaryPath);
        CHECK(appendedLines.size() == 3u);
        CHECK(appendedLines[0] == expectedSummaryHeader);
        CHECK(countCsvColumns(appendedLines[2]) == 30u);
    }

    // processes.csv (30 colunas: 22 + R0..R7 finais)
    {
        auto lines = readAllLines(processesPath);
        CHECK(lines.size() == 1u + res.processes.size());
        CHECK_MSG(lines[0] == expectedProcessesHeader, "Cabecalho de processes.csv divergente");
        CHECK(countCsvColumns(lines[0]) == 30u);
        for (size_t i = 1; i < lines.size(); ++i) {
            CHECK(countCsvColumns(lines[i]) == 30u);
        }
    }

    // cores.csv (10 colunas)
    {
        auto lines = readAllLines(coresPath);
        CHECK(lines.size() == 1u + res.cores.size());
        CHECK_MSG(lines[0] == expectedCoresHeader, "Cabecalho de cores.csv divergente");
        CHECK(countCsvColumns(lines[0]) == 10u);
        for (size_t i = 1; i < lines.size(); ++i) {
            CHECK(countCsvColumns(lines[i]) == 10u);
        }
    }

    // timeline.csv (4 colunas)
    {
        auto lines = readAllLines(timelinePath);
        CHECK(lines.size() == 1u + res.timeline.size());
        CHECK_MSG(lines[0] == expectedTimelineHeader, "Cabecalho de timeline.csv divergente");
        CHECK(countCsvColumns(lines[0]) == 4u);
        for (size_t i = 1; i < lines.size(); ++i) {
            CHECK(countCsvColumns(lines[i]) == 4u);
        }
    }

    // Limpa o diretório temporário ao final
    fs::remove_all(tempDir, ec);
    CHECK(!fs::exists(tempDir));

    ++g_testsPassed;
    std::cout << "[OK] testReporterCSVExportsExactSchemas\n";
}

// ----------------------------------------------------------------------------
// Cenários calculados À MÃO (linha do tempo ciclo a ciclo nos comentários).
// Jobs puramente ALU: 1 ciclo por instrução; pf-cost = 0 (page fault sem stall).
// ----------------------------------------------------------------------------
void testHandComputedRoundRobinTimeline() {
    // 1 núcleo, RR preemptivo Q=4, troca de contexto = 2 ciclos.
    // A=5 instr, B=12 instr, C=3 instr (todos em t=0, ordem A,B,C).
    //   1-4  A roda (quantum esgota)       | 5-6  CS -> B | 7-10 B roda
    //   11-12 CS -> C | 13-15 C roda (fim C=15)
    //   16-17 CS -> A | 18 A roda (fim A=18)
    //   19-20 CS -> B | 21-24 B roda; fila vazia -> quantum renovado | 25-28 B (fim B=28)
    // Espera: A=5..15 (11), B=1..4 + 11..18 (12), C=1..10 (10) -> AWT = 11
    // Retorno: (18+28+15)/3 = 20,333 | busy=20, cs=8 -> util=100%, eficiência=20/28
    std::vector<JobData> jobs = {
        makePureAluJob(1, "A", 5), makePureAluJob(2, "B", 12), makePureAluJob(3, "C", 3)};
    SimConfig cfg;
    cfg.numCores = 1;
    cfg.schedPolicy = SchedulingPolicy::RR;
    cfg.execMode = ExecutionMode::PREEMPTIVE;
    cfg.quantum = 4;
    cfg.contextSwitchCost = 2;
    cfg.pageFaultCost = 0;
    cfg.writeBackCost = 0;
    Kernel k(cfg);
    CHECK(k.loadBatchFromJobs(jobs));
    const SimulationResult r = k.run();
    verifyCycleInvariants(r, "hand_rr");
    CHECK(r.makespan == 28u);
    CHECK(r.processes[0].completionCycle == 18u);
    CHECK(r.processes[1].completionCycle == 28u);
    CHECK(r.processes[2].completionCycle == 15u);
    CHECK(r.processes[0].waitingTime == 11u);
    CHECK(r.processes[1].waitingTime == 12u);
    CHECK(r.processes[2].waitingTime == 10u);
    CHECK(r.processes[1].contextSwitches == 2u);
    CHECK(r.globalMetrics.totalContextSwitches == 4u);
    CHECK_NEAR(r.globalMetrics.avgWaitingTime, 11.0, 1e-9);
    CHECK_NEAR(r.globalMetrics.avgTurnaroundTime, 61.0 / 3.0, 1e-9);
    CHECK_NEAR(r.globalMetrics.avgCpuUtilization, 100.0, 1e-9);
    CHECK_NEAR(r.globalMetrics.avgUsefulEfficiency, 100.0 * 20.0 / 28.0, 1e-9);
    CHECK_NEAR(r.globalMetrics.throughputPer1000Cycles, 3000.0 / 28.0, 1e-9);
    ++g_testsPassed;
    std::cout << "[OK] testHandComputedRoundRobinTimeline\n";
}

void testHandComputedPriorityAgingQuantumRenewal() {
    // 1 núcleo, Prioridade preemptiva, Q=10, aging a cada 27 ciclos em READY, CS=0.
    // A (prio 1, 200 instr) e B (prio 5, 5 instr).
    // B envelhece 5->4->3->2->1 nos ciclos 27, 54, 81 e 108. A tem quantum renovado
    // a cada 10 ciclos (ninguém de prioridade <= 1 pronto); quando B chega a 1 no
    // ciclo 108, A ainda está no meio da fatia 101..110, logo só é preemptado no
    // fim dela (ciclo 111). B roda 111..115 (fim=115); A termina em 205.
    // (Sem a renovação do quantum, A seria preemptado já no ciclo 109.)
    std::vector<JobData> jobs = {makePureAluJob(1, "A", 200, 1), makePureAluJob(2, "B", 5, 5)};
    SimConfig cfg;
    cfg.numCores = 1;
    cfg.schedPolicy = SchedulingPolicy::PRIORITY;
    cfg.execMode = ExecutionMode::PREEMPTIVE;
    cfg.quantum = 10;
    cfg.agingEnabled = true;
    cfg.agingInterval = 27;
    cfg.contextSwitchCost = 0;
    cfg.pageFaultCost = 0;
    cfg.writeBackCost = 0;
    Kernel k(cfg);
    CHECK(k.loadBatchFromJobs(jobs));
    const SimulationResult r = k.run();
    verifyCycleInvariants(r, "hand_prio_aging");
    CHECK_MSG(r.processes[1].completionCycle == 115u,
              "B deveria terminar em 115, obtido " + std::to_string(r.processes[1].completionCycle));
    CHECK(r.processes[1].waitingTime == 110u);
    CHECK(r.processes[0].completionCycle == 205u);
    CHECK(r.processes[0].waitingTime == 5u);

    // Sem aging, B só roda depois de A (starvation enquanto A existir).
    cfg.agingEnabled = false;
    Kernel k2(cfg);
    CHECK(k2.loadBatchFromJobs(jobs));
    const SimulationResult r2 = k2.run();
    CHECK(r2.processes[0].completionCycle == 200u);
    CHECK(r2.processes[1].completionCycle == 205u);
    CHECK(r2.processes[1].waitingTime == 200u);
    ++g_testsPassed;
    std::cout << "[OK] testHandComputedPriorityAgingQuantumRenewal\n";
}

} // namespace

int main() {
    std::cout << "=== Iniciando Suite de Testes: test_multicore ===\n";

    testHandVerifiedMetricsZeroPageFaultCost();
    testHandVerifiedMetricsWithPageFaultCost();
    testNoDynamicAdmissionAfterRun();
    testAbsoluteDeterminism();
    testBaselineRegressionAndFullMatrixSelfCheck();
    testSyntheticMultiPageSevereMemoryPressure();
    testKernelAgingPreventsStarvation();
    testReporterCSVExportsExactSchemas();
    testHandComputedRoundRobinTimeline();
    testHandComputedPriorityAgingQuantumRenewal();

    std::cout << "=== Todos os " << g_testsPassed
              << " testes de test_multicore passaram com sucesso! ===\n";
    return 0;
}
