#include "core.hpp"

#include <algorithm>

Core::Core(int id) : coreId_(id) {
    cpu_.reset();
}

void Core::reset() {
    cpu_.reset();
    state_                = CoreState::IDLE;
    currentPcb_           = nullptr;
    pendingPcb_           = nullptr;
    busyCycles_           = 0;
    idleCycles_           = 0;
    ctxSwitchCycles_      = 0;
    memStallCycles_       = 0;
    instructionsExecuted_ = 0;
    contextSwitches_      = 0;
    execCyclesRemaining_  = 0;
    stallCyclesRemaining_ = 0;
    csCyclesRemaining_    = 0;
    hasRunBefore_         = false;
    pendingHaltAfterExec_ = false;
    pendingErrorAfterExec_ = false;
    pendingErrorMsg_.clear();
}

void Core::loadContextToCPU(ProcessControlBlock* pcb,
                            uint32_t quantum,
                            uint64_t /*currentCycle*/) {
    if (pcb == nullptr) {
        return;
    }

    if (pcb->lastCore >= 0 && pcb->lastCore != coreId_) {
        pcb->migrations++;
    }

    currentPcb_ = pcb;
    pendingPcb_ = nullptr;

    cpu_.getRegisterBank().setContext(pcb->context);
    cpu_.setHalted(pcb->halted);

    pcb->state             = ProcessState::RUNNING;
    pcb->currentCore       = coreId_;
    pcb->quantumRemaining  = quantum;
    pcb->waitingSinceAging = 0;

    execCyclesRemaining_   = 0;
    stallCyclesRemaining_  = 0;
    csCyclesRemaining_     = 0;
    pendingHaltAfterExec_  = false;
    pendingErrorAfterExec_ = false;
    pendingErrorMsg_.clear();

    state_        = CoreState::RUNNING;
    hasRunBefore_ = true;
}

void Core::assignProcess(ProcessControlBlock* pcb,
                         uint32_t quantum,
                         uint32_t csCost,
                         uint64_t currentCycle) {
    if (pcb == nullptr) {
        return;
    }

    // O processo deixou a fila READY e agora está vinculado a este núcleo.
    // Mantemos `effectivePriority` promovida durante o quantum atribuído (para
    // que um processo promovido via aging execute sua fatia sem ser preemptado
    // no ciclo 0 antes de rodar 1 instrução) e resetamos `effectivePriority` para
    // `priority` base ao esgotar o quantum ou ao sofrer preempção.
    pcb->state             = ProcessState::RUNNING;
    pcb->currentCore       = coreId_;
    pcb->quantumRemaining  = quantum;
    pcb->waitingSinceAging = 0;

    if (!hasRunBefore_) {
        // Primeira carga fria do núcleo: custo 0 de troca de contexto.
        loadContextToCPU(pcb, quantum, currentCycle);
        return;
    }

    // Troca subsequente de processo neste núcleo.
    contextSwitches_++;
    pcb->contextSwitches++;

    if (csCost == 0) {
        loadContextToCPU(pcb, quantum, currentCycle);
        return;
    }

    currentPcb_            = nullptr;
    pendingPcb_            = pcb;
    csCyclesRemaining_     = csCost;
    execCyclesRemaining_   = 0;
    stallCyclesRemaining_  = 0;
    pendingHaltAfterExec_  = false;
    pendingErrorAfterExec_ = false;
    pendingErrorMsg_.clear();
    state_                 = CoreState::CONTEXT_SWITCH;
}

ProcessControlBlock* Core::preemptProcess() {
    if (currentPcb_ == nullptr) {
        return nullptr;
    }

    ProcessControlBlock* preempted = currentPcb_;
    preempted->context             = cpu_.getRegisterBank().getContext();
    preempted->halted              = cpu_.isHalted();
    preempted->state               = ProcessState::READY;
    preempted->currentCore         = -1;
    preempted->lastCore            = coreId_;
    preempted->effectivePriority   = preempted->priority;
    preempted->waitingSinceAging   = 0;

    currentPcb_            = nullptr;
    execCyclesRemaining_   = 0;
    stallCyclesRemaining_  = 0;
    pendingHaltAfterExec_  = false;
    pendingErrorAfterExec_ = false;
    pendingErrorMsg_.clear();
    state_                 = CoreState::IDLE;

    return preempted;
}

void Core::tick(IMemoryBus& memBus, uint64_t currentCycle) {
    // 1. Núcleo ocioso
    if (state_ == CoreState::IDLE) {
        idleCycles_++;
        return;
    }

    // 2. Troca de contexto em andamento
    if (state_ == CoreState::CONTEXT_SWITCH) {
        ctxSwitchCycles_++;
        if (pendingPcb_ != nullptr) {
            pendingPcb_->ctxSwitchCycles++;
        }
        if (csCyclesRemaining_ > 0) {
            csCyclesRemaining_--;
        }
        if (csCyclesRemaining_ == 0 && pendingPcb_ != nullptr) {
            loadContextToCPU(pendingPcb_, pendingPcb_->quantumRemaining, currentCycle);
        }
        return;
    }

    auto consumeBusyCycle = [this]() {
        busyCycles_++;
        currentPcb_->cpuBusyCycles++;
        if (currentPcb_->cpuBusyCycles < currentPcb_->estimatedBurst) {
            currentPcb_->remainingBurst = static_cast<uint32_t>(
                currentPcb_->estimatedBurst - currentPcb_->cpuBusyCycles);
        } else {
            currentPcb_->remainingBurst = 1;
        }
        if (currentPcb_->quantumRemaining > 0) {
            currentPcb_->quantumRemaining--;
            if (currentPcb_->quantumRemaining == 0) {
                // Ao concluir o quantum, retorna effectivePriority à prioridade base.
                currentPcb_->effectivePriority = currentPcb_->priority;
            }
        }
    };

    auto finalizeInstruction = [this]() {
        if (!pendingErrorAfterExec_) {
            instructionsExecuted_++;
            currentPcb_->instructionsExecuted++;
        }
        currentPcb_->context = cpu_.getRegisterBank().getContext();
        if (pendingHaltAfterExec_ || pendingErrorAfterExec_) {
            currentPcb_->halted = true;
            if (pendingErrorAfterExec_) {
                currentPcb_->kernelError  = true;
                currentPcb_->errorMessage = pendingErrorMsg_;
            }
            pendingHaltAfterExec_  = false;
            pendingErrorAfterExec_ = false;
            pendingErrorMsg_.clear();
        }
    };

    // 3. Stall de memória (Page Fault / Dirty Write-Back)
    if (state_ == CoreState::MEM_STALL) {
        memStallCycles_++;
        if (currentPcb_ != nullptr) {
            currentPcb_->memStallCycles++;
        }
        if (stallCyclesRemaining_ > 0) {
            stallCyclesRemaining_--;
        }
        if (stallCyclesRemaining_ == 0) {
            if (execCyclesRemaining_ > 0) {
                state_ = CoreState::RUNNING;
            } else if (currentPcb_ != nullptr) {
                finalizeInstruction();
                state_ = CoreState::RUNNING;
            }
        }
        return;
    }

    // 4. Execução útil (RUNNING)
    if (currentPcb_ == nullptr) {
        state_ = CoreState::IDLE;
        idleCycles_++;
        return;
    }

    // Marca firstRunCycle = instante de início da primeira execução (currentCycle - 1):
    // para carga fria no ciclo 1 (t ∈ [0,1]), firstRunCycle = 0 -> responseTime = 0.
    if (currentPcb_->firstRunCycle < 0) {
        currentPcb_->firstRunCycle =
            (currentCycle > 0) ? static_cast<int64_t>(currentCycle - 1) : 0;
    }

    if (execCyclesRemaining_ == 0 && stallCyclesRemaining_ == 0) {
        // Fronteira limpa: inicia nova instrução via CPU::step (MMU já contabiliza
        // pageHits/pageFaults/swapOuts/dirtyWriteBacks no PCB — não duplicar aqui!).
        StepResult sr = cpu_.step(memBus, currentPcb_->pid, currentCycle);

        pendingHaltAfterExec_  = sr.halted;
        pendingErrorAfterExec_ = sr.error;
        pendingErrorMsg_       = sr.errorMessage;

        if (sr.stallCycles > 0) {
            // Este ciclo atual é o 1º ciclo de MEM_STALL
            memStallCycles_++;
            currentPcb_->memStallCycles++;
            stallCyclesRemaining_ = sr.stallCycles - 1;
            execCyclesRemaining_  = sr.busyCycles;
            if (stallCyclesRemaining_ > 0) {
                state_ = CoreState::MEM_STALL;
            } else if (execCyclesRemaining_ > 0) {
                state_ = CoreState::RUNNING;
            } else {
                finalizeInstruction();
                state_ = CoreState::RUNNING;
            }
            return;
        }

        // Sem page fault: este ciclo atual é o 1º ciclo útil (RUNNING)
        consumeBusyCycle();
        execCyclesRemaining_ = (sr.busyCycles > 0) ? (sr.busyCycles - 1) : 0;
        if (execCyclesRemaining_ == 0) {
            finalizeInstruction();
        }
        return;
    }

    // Continuação de instrução multi-ciclo (ex.: LOAD/STORE ou pós-MEM_STALL)
    consumeBusyCycle();
    if (execCyclesRemaining_ > 0) {
        execCyclesRemaining_--;
    }
    if (execCyclesRemaining_ == 0) {
        finalizeInstruction();
    }
}

bool Core::isIdle() const noexcept {
    return state_ == CoreState::IDLE &&
           currentPcb_ == nullptr &&
           pendingPcb_ == nullptr;
}

bool Core::isRunning() const noexcept {
    return state_ == CoreState::RUNNING && currentPcb_ != nullptr;
}

bool Core::canBePreempted() const noexcept {
    return state_ == CoreState::RUNNING &&
           currentPcb_ != nullptr &&
           execCyclesRemaining_ == 0 &&
           stallCyclesRemaining_ == 0 &&
           !pendingHaltAfterExec_ &&
           !pendingErrorAfterExec_ &&
           !currentPcb_->halted &&
           !currentPcb_->kernelError;
}

bool Core::hasProcessFinished() const noexcept {
    return currentPcb_ != nullptr &&
           execCyclesRemaining_ == 0 &&
           stallCyclesRemaining_ == 0 &&
           (currentPcb_->halted || currentPcb_->kernelError);
}

ProcessControlBlock* Core::releaseFinishedProcess(uint64_t currentCycle) {
    if (currentPcb_ == nullptr) {
        return nullptr;
    }

    ProcessControlBlock* finished = currentPcb_;
    finished->context             = cpu_.getRegisterBank().getContext();
    finished->state               = ProcessState::TERMINATED;
    finished->completionCycle     = currentCycle;
    finished->currentCore         = -1;
    finished->lastCore            = coreId_;

    currentPcb_            = nullptr;
    execCyclesRemaining_   = 0;
    stallCyclesRemaining_  = 0;
    pendingHaltAfterExec_  = false;
    pendingErrorAfterExec_ = false;
    pendingErrorMsg_.clear();
    state_                 = CoreState::IDLE;

    return finished;
}
