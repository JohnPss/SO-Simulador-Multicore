#include "kernel.hpp"

#include "../../loader/parser.hpp"
#include <algorithm>
#include <iomanip>
#include <sstream>

Kernel::Kernel(const SimConfig& config) : config_(config) {
    if (config_.numCores == 0) {
        config_.numCores = 1;
    }

    cores_.reserve(config_.numCores);
    for (uint32_t i = 0; i < config_.numCores; ++i) {
        cores_.emplace_back(static_cast<int>(i));
    }

    mmu_ = std::make_unique<MMU>(config_.numFrames,
                                 config_.memPolicy,
                                 config_.offsetBits,
                                 config_.pageFaultCost,
                                 config_.writeBackCost);

    scheduler_ = createScheduler(config_.schedPolicy,
                                 config_.execMode,
                                 config_.quantum,
                                 config_.agingEnabled,
                                 config_.agingInterval);
}

std::unique_ptr<ProcessControlBlock> Kernel::buildPcbFromJob(int pid,
                                                             const JobData& job) const {
    auto pcb = std::make_unique<ProcessControlBlock>();
    pcb->pid  = pid;
    pcb->name = job.nomeArquivo.empty()
                    ? ("job_" + std::to_string(pid))
                    : job.nomeArquivo;

    pcb->priority          = std::clamp(job.priority, MIN_PRIORITY, MAX_PRIORITY);
    pcb->effectivePriority = pcb->priority;
    pcb->codeSize          = static_cast<uint16_t>(job.instrucoes.size());
    pcb->estimatedBurst    = (job.hasExplicitBurst && job.estimatedBurst > 0)
                                 ? job.estimatedBurst
                                 : std::max<uint32_t>(1u, static_cast<uint32_t>(job.instrucoes.size()));
    pcb->remainingBurst    = pcb->estimatedBurst;
    pcb->waitingSinceAging = 0;

    pcb->state            = ProcessState::NEW;
    pcb->currentCore      = -1;
    pcb->lastCore         = -1;
    pcb->quantumRemaining = 0;
    pcb->context          = CPUContext{{0, 0, 0, 0, 0, 0, 0, 0}, 0, 0};
    pcb->halted           = false;
    pcb->kernelError      = false;
    pcb->errorMessage.clear();
    pcb->arrivalCycle  = 0;
    pcb->firstRunCycle = -1;

    // Dimensiona o espaço lógico como múltiplo exato de blockSize cobrindo .text e .data
    const uint32_t blockSize = mmu_->getBlockSize();
    uint32_t maxEnd = std::max<uint32_t>(blockSize, static_cast<uint32_t>(job.instrucoes.size()));
    for (const auto& kv : job.variaveis) {
        const uint32_t endAddr = static_cast<uint32_t>(kv.first) + 1u;
        if (endAddr > maxEnd) {
            maxEnd = endAddr;
        }
    }

    uint32_t numPages = (maxEnd + blockSize - 1u) / blockSize;
    uint32_t memSize  = numPages * blockSize;

    // Limite máximo representável em uint16_t preservando alinhamento por bloco
    const uint32_t maxAlignedMem = (0xFFFFu / blockSize) * blockSize;
    if (memSize > maxAlignedMem) {
        memSize  = maxAlignedMem;
        numPages = memSize / blockSize;
    }

    pcb->logicalMemSize = static_cast<uint16_t>(memSize);
    pcb->swapImage.assign(memSize, 0u);

    for (size_t i = 0; i < job.instrucoes.size() && i < memSize; ++i) {
        pcb->swapImage[i] = job.instrucoes[i];
    }

    pcb->dataAddresses.reserve(job.variaveis.size());
    for (const auto& kv : job.variaveis) {
        if (kv.first < memSize) {
            pcb->swapImage[kv.first] = kv.second;
            pcb->dataAddresses.push_back(kv.first);
        }
    }

    pcb->pageTable.resize(numPages);
    for (uint32_t p = 0; p < numPages; ++p) {
        PageTableEntry& entry = pcb->pageTable.getEntry(static_cast<uint16_t>(p));
        entry.isCode          = (p * blockSize < static_cast<uint32_t>(pcb->codeSize));
    }

    return pcb;
}

bool Kernel::allProcessesTerminated() const noexcept {
    for (const auto& pcbPtr : pcbs_) {
        if (pcbPtr->state != ProcessState::TERMINATED) {
            return false;
        }
    }
    return true;
}

bool Kernel::loadBatch(const std::vector<std::string>& jobFiles) {
    // Proibição estrita de admissão de novos processos após o início da simulação
    if (simulationStarted_ || jobFiles.empty()) {
        return false;
    }

    std::vector<JobData> parsedJobs;
    parsedJobs.reserve(jobFiles.size());

    for (size_t i = 0; i < jobFiles.size(); ++i) {
        JobData job;
        if (!JobParser::carregarArquivo(jobFiles[i], job)) {
            return false;
        }
        job.id = static_cast<int>(i + 1);
        if (job.nomeArquivo.empty()) {
            job.nomeArquivo = jobFiles[i];
        }
        parsedJobs.push_back(std::move(job));
    }

    return loadBatchFromJobs(parsedJobs);
}

bool Kernel::loadBatchFromJobs(const std::vector<JobData>& jobs) {
    // Proibição estrita de admissão de novos processos após o início da simulação
    if (simulationStarted_ || jobs.empty()) {
        return false;
    }

    pcbs_.clear();
    loadedJobs_ = jobs;
    timeline_.clear();
    globalCycle_        = 0;
    simulationFinished_ = false;
    mmu_->reset();
    scheduler_->reset();
    for (auto& core : cores_) {
        core.reset();
    }

    pcbs_.reserve(loadedJobs_.size());
    for (size_t i = 0; i < loadedJobs_.size(); ++i) {
        const int pid     = static_cast<int>(i + 1);
        loadedJobs_[i].id = pid;

        auto pcb     = buildPcbFromJob(pid, loadedJobs_[i]);
        pcb->state   = ProcessState::READY;
        mmu_->registerProcess(pcb.get());
        scheduler_->enqueue(pcb.get());
        pcbs_.push_back(std::move(pcb));
    }

    batchLoaded_ = true;
    return true;
}

SimulationResult Kernel::run() {
    if (simulationFinished_) {
        return result_;
    }

    if (!batchLoaded_ || pcbs_.empty()) {
        result_                 = SimulationResult{};
        result_.config          = config_;
        result_.makespan        = 0;
        result_.selfCheckPassed = true;
        return result_;
    }

    simulationStarted_ = true;
    globalCycle_       = 0;
    timeline_.clear();

    // Motor determinístico lockstep ciclo a ciclo (ordem estrita 0..n-1)
    while (!allProcessesTerminated()) {
        globalCycle_++;

        // 1. Avalia preempção em núcleos na fronteira limpa de instrução
        for (auto& core : cores_) {
            if (!core.canBePreempted()) {
                continue;
            }
            ProcessControlBlock* running = core.getCurrentPcb();
            if (scheduler_->shouldPreempt(running)) {
                ProcessControlBlock* preempted = core.preemptProcess();
                if (preempted != nullptr) {
                    scheduler_->enqueue(preempted);
                }
            } else if (config_.execMode == ExecutionMode::PREEMPTIVE &&
                       running->quantumRemaining == 0) {
                // Quantum esgotado sem preempção (nenhum processo apto a assumir o
                // núcleo): o processo continua e recebe uma NOVA fatia completa,
                // como no RR clássico. Sem esta renovação o processo seguiria com
                // quantum 0 e seria preemptado na primeira fronteira de instrução
                // em que surgisse um concorrente, no meio de uma fatia "implícita".
                running->quantumRemaining = config_.quantum;
            }
        }

        // 2. Despacha processos READY para núcleos ociosos
        for (auto& core : cores_) {
            if (core.isIdle() && scheduler_->hasReady()) {
                ProcessControlBlock* next = scheduler_->dequeue();
                if (next != nullptr) {
                    core.assignProcess(next,
                                       config_.quantum,
                                       config_.contextSwitchCost,
                                       globalCycle_);
                }
            }
        }

        // 3. Avança exatamente 1 ciclo em cada núcleo e grava timeline exato
        for (auto& core : cores_) {
            const uint64_t busyBefore  = core.getBusyCycles();
            const uint64_t stallBefore = core.getMemStallCycles();
            const uint64_t csBefore    = core.getCtxSwitchCycles();
            const int pidBefore        = core.getActivePid();

            core.tick(*mmu_, globalCycle_);

            if (config_.traceEnabled) {
                CoreState tickState = CoreState::IDLE;
                if (core.getBusyCycles() > busyBefore) {
                    tickState = CoreState::RUNNING;
                } else if (core.getMemStallCycles() > stallBefore) {
                    tickState = CoreState::MEM_STALL;
                } else if (core.getCtxSwitchCycles() > csBefore) {
                    tickState = CoreState::CONTEXT_SWITCH;
                }
                const int tickPid = (tickState == CoreState::IDLE) ? -1 : pidBefore;
                timeline_.push_back(TimelineEvent{
                    globalCycle_, core.getCoreId(), tickPid, tickState});
            }
        }

        // 4. Contabiliza espera para todos os processos que permaneceram em READY
        for (auto& pcbPtr : pcbs_) {
            if (pcbPtr->state == ProcessState::READY) {
                pcbPtr->waitingCycles++;
            }
        }
        scheduler_->onTickWaiting(globalCycle_);

        // 5. Recolhe processos finalizados (ou que ultrapassaram maxCyclesPerJob)
        for (auto& core : cores_) {
            ProcessControlBlock* cur = core.getCurrentPcb();
            const bool exceededLimit =
                (cur != nullptr &&
                 config_.maxCyclesPerJob > 0 &&
                 !core.hasProcessFinished() &&
                 cur->cpuBusyCycles >= config_.maxCyclesPerJob);

            if (exceededLimit) {
                cur->halted       = true;
                cur->kernelError  = true;
                cur->errorMessage = "Limite maximo de ciclos excedido (" +
                                    std::to_string(config_.maxCyclesPerJob) + ").";
            }

            if (core.hasProcessFinished() || exceededLimit) {
                ProcessControlBlock* finished = core.releaseFinishedProcess(globalCycle_);
                if (finished != nullptr) {
                    mmu_->releaseProcessFrames(finished->pid, /*writeBackDirty=*/true);
                }
            }
        }
    }

    simulationFinished_ = true;

    // Consolida métricas finais da simulação
    result_          = SimulationResult{};
    result_.config   = config_;
    result_.makespan = globalCycle_;
    result_.mmuStats = mmu_->getStats();

    result_.processes.reserve(pcbs_.size());
    for (const auto& pcbPtr : pcbs_) {
        result_.processes.push_back(MetricsCollector::collectProcess(*pcbPtr));
    }

    result_.cores.reserve(cores_.size());
    for (const auto& core : cores_) {
        result_.cores.push_back(MetricsCollector::collectCore(core, globalCycle_));
    }

    result_.globalMetrics = MetricsCollector::collectGlobal(
        result_.processes, result_.cores, result_.mmuStats, globalCycle_);

    if (config_.traceEnabled) {
        result_.timeline = timeline_;
    }

    if (config_.selfCheckEnabled) {
        result_.selfCheckPassed = runSelfCheck(result_.selfCheckReport);
    } else {
        result_.selfCheckPassed = true;
        result_.selfCheckReport.clear();
    }

    return result_;
}

bool Kernel::runSelfCheck(std::string& reportOut) const {
    if (!simulationFinished_) {
        reportOut = "Self-check falhou: simulacao ainda nao foi concluida.";
        return false;
    }

    SimConfig refCfg;
    refCfg.numCores          = 1;
    refCfg.schedPolicy       = SchedulingPolicy::FCFS;
    refCfg.execMode          = ExecutionMode::NON_PREEMPTIVE;
    refCfg.quantum           = DEFAULT_QUANTUM;
    refCfg.agingEnabled      = false;
    refCfg.agingInterval     = DEFAULT_AGING_INTERVAL;
    refCfg.contextSwitchCost = 0;
    refCfg.memPolicy         = ReplacementPolicyType::LRU;
    refCfg.offsetBits        = config_.offsetBits;
    refCfg.numFrames         = refCfg.maxSupportedFrames();
    refCfg.pageFaultCost     = 0;
    refCfg.writeBackCost     = 0;
    refCfg.traceEnabled      = false;
    refCfg.selfCheckEnabled  = false;
    refCfg.maxCyclesPerJob   = config_.maxCyclesPerJob;

    Kernel refKernel(refCfg);
    if (!refKernel.loadBatchFromJobs(loadedJobs_)) {
        reportOut = "Self-check falhou: erro ao carregar lote de referencia.";
        return false;
    }
    refKernel.run();

    const auto& refPcbs = refKernel.getPCBs();
    if (refPcbs.size() != pcbs_.size()) {
        reportOut = "Self-check falhou: quantidade de processos divergente.";
        return false;
    }

    std::ostringstream diffs;
    bool allOk = true;

    for (size_t i = 0; i < pcbs_.size(); ++i) {
        const ProcessControlBlock& actual = *pcbs_[i];
        const ProcessControlBlock& ref    = *refPcbs[i];

        if (actual.halted != ref.halted) {
            allOk = false;
            diffs << "[PID " << actual.pid << " (" << actual.name << ")] halted divergente: atual="
                  << actual.halted << " ref=" << ref.halted << "\n";
        }
        if (actual.kernelError != ref.kernelError) {
            allOk = false;
            diffs << "[PID " << actual.pid << " (" << actual.name << ")] kernelError divergente: atual="
                  << actual.kernelError << " ref=" << ref.kernelError << "\n";
        }
        if (actual.context.PC != ref.context.PC) {
            allOk = false;
            diffs << "[PID " << actual.pid << " (" << actual.name << ")] PC divergente: atual=0x"
                  << std::hex << std::uppercase << std::setw(4) << std::setfill('0')
                  << actual.context.PC << " ref=0x" << std::setw(4) << ref.context.PC
                  << std::dec << "\n";
        }
        for (size_t r = 0; r < RegisterBank::NUM_REGISTERS; ++r) {
            if (actual.context.R[r] != ref.context.R[r]) {
                allOk = false;
                diffs << "[PID " << actual.pid << " (" << actual.name << ")] R" << r
                      << " divergente: atual=0x" << std::hex << std::uppercase
                      << std::setw(4) << std::setfill('0') << actual.context.R[r]
                      << " ref=0x" << std::setw(4) << ref.context.R[r] << std::dec << "\n";
            }
        }
        for (const auto& kv : loadedJobs_[i].variaveis) {
            const uint16_t addr      = kv.first;
            const uint16_t actualVal = mmu_->readLogicalDirect(actual.pid, addr);
            const uint16_t refVal    = refKernel.getMMU().readLogicalDirect(ref.pid, addr);
            if (actualVal != refVal) {
                allOk = false;
                diffs << "[PID " << actual.pid << " (" << actual.name << ")] MEM[0x"
                      << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << addr
                      << "] divergente: atual=0x" << std::setw(4) << actualVal
                      << " ref=0x" << std::setw(4) << refVal << std::dec << "\n";
            }
        }
    }

    if (allOk) {
        reportOut = "Self-check OK: " + std::to_string(pcbs_.size()) +
                    " processos validados 100% contra referencia single-core.";
    } else {
        reportOut = diffs.str();
    }
    return allOk;
}
