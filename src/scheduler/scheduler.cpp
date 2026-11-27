#include "scheduler.hpp"

#include <algorithm>
#include <limits>

// ============================================================================
// FCFSScheduler — First-Come, First-Served
// ============================================================================

FCFSScheduler::FCFSScheduler(ExecutionMode mode, uint32_t quantum)
    : mode_(mode), quantum_(quantum) {}

void FCFSScheduler::enqueue(ProcessControlBlock* pcb) {
    if (pcb == nullptr) {
        return;
    }
    readyQueue_.push_back(pcb);
}

ProcessControlBlock* FCFSScheduler::dequeue() {
    if (readyQueue_.empty()) {
        return nullptr;
    }
    ProcessControlBlock* next = readyQueue_.front();
    readyQueue_.pop_front();
    return next;
}

bool FCFSScheduler::hasReady() const {
    return !readyQueue_.empty();
}

size_t FCFSScheduler::readyCount() const {
    return readyQueue_.size();
}

bool FCFSScheduler::shouldPreempt(const ProcessControlBlock* running) const {
    if (mode_ == ExecutionMode::NON_PREEMPTIVE || running == nullptr || readyQueue_.empty()) {
        return false;
    }
    return running->quantumRemaining == 0;
}

void FCFSScheduler::onTickWaiting(uint64_t /*currentCycle*/) {}

std::string FCFSScheduler::policyName() const {
    return schedulingPolicyToString(SchedulingPolicy::FCFS);
}

SchedulingPolicy FCFSScheduler::policyType() const {
    return SchedulingPolicy::FCFS;
}

ExecutionMode FCFSScheduler::executionMode() const {
    return mode_;
}

uint32_t FCFSScheduler::quantum() const {
    return quantum_;
}

void FCFSScheduler::reset() {
    readyQueue_.clear();
}

// ============================================================================
// SJNScheduler — Shortest Job Next / SRTN com Quantum
// ============================================================================

SJNScheduler::SJNScheduler(ExecutionMode mode, uint32_t quantum)
    : mode_(mode), quantum_(quantum) {}

void SJNScheduler::enqueue(ProcessControlBlock* pcb) {
    if (pcb == nullptr) {
        return;
    }
    readyList_.push_back(pcb);
}

ProcessControlBlock* SJNScheduler::dequeue() {
    if (readyList_.empty()) {
        return nullptr;
    }

    auto metric = [this](const ProcessControlBlock* p) noexcept -> uint32_t {
        return (mode_ == ExecutionMode::PREEMPTIVE) ? p->remainingBurst : p->estimatedBurst;
    };

    auto bestIt = readyList_.begin();
    for (auto it = std::next(readyList_.begin()); it != readyList_.end(); ++it) {
        const uint32_t curMetric  = metric(*it);
        const uint32_t bestMetric = metric(*bestIt);
        if (curMetric < bestMetric ||
            (curMetric == bestMetric && (*it)->pid < (*bestIt)->pid)) {
            bestIt = it;
        }
    }

    ProcessControlBlock* selected = *bestIt;
    readyList_.erase(bestIt);
    return selected;
}

bool SJNScheduler::hasReady() const {
    return !readyList_.empty();
}

size_t SJNScheduler::readyCount() const {
    return readyList_.size();
}

bool SJNScheduler::shouldPreempt(const ProcessControlBlock* running) const {
    if (mode_ == ExecutionMode::NON_PREEMPTIVE || running == nullptr || readyList_.empty()) {
        return false;
    }

    const ProcessControlBlock* bestReady = readyList_.front();
    for (size_t i = 1; i < readyList_.size(); ++i) {
        const ProcessControlBlock* candidate = readyList_[i];
        if (candidate->remainingBurst < bestReady->remainingBurst ||
            (candidate->remainingBurst == bestReady->remainingBurst &&
             candidate->pid < bestReady->pid)) {
            bestReady = candidate;
        }
    }

    // SRTN: preempta imediatamente se houver processo pronto estritamente mais curto.
    if (bestReady->remainingBurst < running->remainingBurst) {
        return true;
    }

    // Ao fim do quantum, reavalia empate por desempate determinístico de menor PID
    // (evitando auto-preempção inútil quando o processo atual continuaria sendo escolhido).
    if (running->quantumRemaining == 0 &&
        bestReady->remainingBurst == running->remainingBurst &&
        bestReady->pid < running->pid) {
        return true;
    }

    return false;
}

void SJNScheduler::onTickWaiting(uint64_t /*currentCycle*/) {}

std::string SJNScheduler::policyName() const {
    return schedulingPolicyToString(SchedulingPolicy::SJN);
}

SchedulingPolicy SJNScheduler::policyType() const {
    return SchedulingPolicy::SJN;
}

ExecutionMode SJNScheduler::executionMode() const {
    return mode_;
}

uint32_t SJNScheduler::quantum() const {
    return quantum_;
}

void SJNScheduler::reset() {
    readyList_.clear();
}

// ============================================================================
// RRScheduler — Round Robin
// ============================================================================

RRScheduler::RRScheduler(ExecutionMode mode, uint32_t quantum)
    : mode_(mode), quantum_(quantum) {}

void RRScheduler::enqueue(ProcessControlBlock* pcb) {
    if (pcb == nullptr) {
        return;
    }
    readyQueue_.push_back(pcb);
}

ProcessControlBlock* RRScheduler::dequeue() {
    if (readyQueue_.empty()) {
        return nullptr;
    }
    ProcessControlBlock* next = readyQueue_.front();
    readyQueue_.pop_front();
    return next;
}

bool RRScheduler::hasReady() const {
    return !readyQueue_.empty();
}

size_t RRScheduler::readyCount() const {
    return readyQueue_.size();
}

bool RRScheduler::shouldPreempt(const ProcessControlBlock* running) const {
    if (mode_ == ExecutionMode::NON_PREEMPTIVE || running == nullptr || readyQueue_.empty()) {
        return false;
    }
    return running->quantumRemaining == 0;
}

void RRScheduler::onTickWaiting(uint64_t /*currentCycle*/) {}

std::string RRScheduler::policyName() const {
    return schedulingPolicyToString(SchedulingPolicy::RR);
}

SchedulingPolicy RRScheduler::policyType() const {
    return SchedulingPolicy::RR;
}

ExecutionMode RRScheduler::executionMode() const {
    return mode_;
}

uint32_t RRScheduler::quantum() const {
    return quantum_;
}

void RRScheduler::reset() {
    readyQueue_.clear();
}

// ============================================================================
// PriorityScheduler — Escalonamento por Prioridade (+ Aging no modo preemptivo)
// ============================================================================

PriorityScheduler::PriorityScheduler(ExecutionMode mode,
                                     uint32_t quantum,
                                     bool agingEnabled,
                                     uint32_t agingInterval)
    : mode_(mode),
      quantum_(quantum),
      agingEnabled_(agingEnabled),
      agingInterval_(agingInterval) {}

void PriorityScheduler::enqueue(ProcessControlBlock* pcb) {
    if (pcb == nullptr) {
        return;
    }
    readyList_.push_back(pcb);
}

ProcessControlBlock* PriorityScheduler::dequeue() {
    if (readyList_.empty()) {
        return nullptr;
    }

    // Menor effectivePriority = maior prioridade (1 = mais alta, 5 = mais baixa).
    // Comparação estrita (<) garante desempate determinístico por ordem FIFO na fila.
    auto bestIt = readyList_.begin();
    for (auto it = std::next(readyList_.begin()); it != readyList_.end(); ++it) {
        if ((*it)->effectivePriority < (*bestIt)->effectivePriority) {
            bestIt = it;
        }
    }

    ProcessControlBlock* selected = *bestIt;
    readyList_.erase(bestIt);
    return selected;
}

bool PriorityScheduler::hasReady() const {
    return !readyList_.empty();
}

size_t PriorityScheduler::readyCount() const {
    return readyList_.size();
}

bool PriorityScheduler::shouldPreempt(const ProcessControlBlock* running) const {
    if (mode_ == ExecutionMode::NON_PREEMPTIVE || running == nullptr || readyList_.empty()) {
        return false;
    }

    int bestPriority = std::numeric_limits<int>::max();
    for (const ProcessControlBlock* candidate : readyList_) {
        if (candidate->effectivePriority < bestPriority) {
            bestPriority = candidate->effectivePriority;
        }
    }

    // (a) Preempção imediata por processo pronto de prioridade efetiva mais alta (incl. aging).
    if (bestPriority < running->effectivePriority) {
        return true;
    }

    // (b) Rodízio por quantum entre processos de mesma prioridade efetiva.
    if (running->quantumRemaining == 0 && bestPriority <= running->effectivePriority) {
        return true;
    }

    return false;
}

void PriorityScheduler::onTickWaiting(uint64_t /*currentCycle*/) {
    if (mode_ != ExecutionMode::PREEMPTIVE || !agingEnabled_ || agingInterval_ == 0) {
        return;
    }

    for (ProcessControlBlock* pcb : readyList_) {
        if (pcb == nullptr) {
            continue;
        }
        pcb->waitingSinceAging++;
        if (pcb->waitingSinceAging >= agingInterval_) {
            pcb->waitingSinceAging = 0;
            pcb->effectivePriority = std::max(MIN_PRIORITY, pcb->effectivePriority - 1);
        }
    }
}

std::string PriorityScheduler::policyName() const {
    return schedulingPolicyToString(SchedulingPolicy::PRIORITY);
}

SchedulingPolicy PriorityScheduler::policyType() const {
    return SchedulingPolicy::PRIORITY;
}

ExecutionMode PriorityScheduler::executionMode() const {
    return mode_;
}

uint32_t PriorityScheduler::quantum() const {
    return quantum_;
}

void PriorityScheduler::reset() {
    readyList_.clear();
}

// ============================================================================
// Factory createScheduler
// ============================================================================

std::unique_ptr<IScheduler> createScheduler(SchedulingPolicy policy,
                                            ExecutionMode mode,
                                            uint32_t quantum,
                                            bool agingEnabled,
                                            uint32_t agingInterval) {
    switch (policy) {
        case SchedulingPolicy::FCFS:
            return std::make_unique<FCFSScheduler>(mode, quantum);
        case SchedulingPolicy::SJN:
            return std::make_unique<SJNScheduler>(mode, quantum);
        case SchedulingPolicy::RR:
            return std::make_unique<RRScheduler>(mode, quantum);
        case SchedulingPolicy::PRIORITY:
            return std::make_unique<PriorityScheduler>(mode, quantum, agingEnabled, agingInterval);
    }
    return std::make_unique<FCFSScheduler>(mode, quantum);
}
