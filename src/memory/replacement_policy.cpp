#include "replacement_policy.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

// ============================================================================
// FIFOPolicy — First-In, First-Out
// ============================================================================

int FIFOPolicy::selectVictim(std::vector<FrameInfo>& frames,
                             uint64_t /*currentCycle*/) {
    // Descarta entradas obsoletas na frente da fila (quadros já liberados ou fora do intervalo)
    while (!loadQueue_.empty()) {
        const int candidate = loadQueue_.front();
        if (candidate >= 0 &&
            static_cast<size_t>(candidate) < frames.size() &&
            frames[static_cast<size_t>(candidate)].occupied) {
            return candidate;
        }
        loadQueue_.pop_front();
    }

    // Fallback determinístico caso frames tenham sido populados diretamente sem onPageLoad
    int victim = -1;
    uint64_t oldestCycle = std::numeric_limits<uint64_t>::max();
    for (size_t i = 0; i < frames.size(); ++i) {
        if (!frames[i].occupied) {
            continue;
        }
        if (victim == -1 || frames[i].loadedCycle < oldestCycle) {
            oldestCycle = frames[i].loadedCycle;
            victim = static_cast<int>(i);
        }
    }
    return victim;
}

void FIFOPolicy::onPageLoad(int frameId, uint64_t /*currentCycle*/) {
    if (frameId < 0) {
        return;
    }
    loadQueue_.erase(
        std::remove(loadQueue_.begin(), loadQueue_.end(), frameId),
        loadQueue_.end());
    loadQueue_.push_back(frameId);
}

void FIFOPolicy::onPageAccess(int /*frameId*/, uint64_t /*currentCycle*/) {
    // FIFO ignora acessos subsequentes; apenas a ordem de carga importa.
}

void FIFOPolicy::onFrameReleased(int frameId) {
    loadQueue_.erase(
        std::remove(loadQueue_.begin(), loadQueue_.end(), frameId),
        loadQueue_.end());
}

void FIFOPolicy::reset() {
    loadQueue_.clear();
}

std::string FIFOPolicy::name() const {
    return "FIFO";
}

ReplacementPolicyType FIFOPolicy::type() const {
    return ReplacementPolicyType::FIFO;
}

// ============================================================================
// LRUPolicy — Least Recently Used
// ============================================================================

int LRUPolicy::selectVictim(std::vector<FrameInfo>& frames,
                            uint64_t /*currentCycle*/) {
    int victim = -1;
    uint64_t bestSeq = std::numeric_limits<uint64_t>::max();
    uint64_t bestCycle = std::numeric_limits<uint64_t>::max();

    for (size_t i = 0; i < frames.size(); ++i) {
        if (!frames[i].occupied) {
            continue;
        }

        const uint64_t seq = (i < accessOrder_.size()) ? accessOrder_[i] : 0u;
        const uint64_t cycle = frames[i].lastAccessCycle;

        if (victim == -1 ||
            seq < bestSeq ||
            (seq == bestSeq && cycle < bestCycle)) {
            victim = static_cast<int>(i);
            bestSeq = seq;
            bestCycle = cycle;
        }
    }
    return victim;
}

void LRUPolicy::onPageLoad(int frameId, uint64_t /*currentCycle*/) {
    if (frameId < 0) {
        return;
    }
    const size_t idx = static_cast<size_t>(frameId);
    if (idx >= accessOrder_.size()) {
        accessOrder_.resize(idx + 1u, 0u);
    }
    accessOrder_[idx] = ++accessSeq_;
}

void LRUPolicy::onPageAccess(int frameId, uint64_t /*currentCycle*/) {
    if (frameId < 0) {
        return;
    }
    const size_t idx = static_cast<size_t>(frameId);
    if (idx >= accessOrder_.size()) {
        accessOrder_.resize(idx + 1u, 0u);
    }
    accessOrder_[idx] = ++accessSeq_;
}

void LRUPolicy::onFrameReleased(int frameId) {
    if (frameId >= 0 && static_cast<size_t>(frameId) < accessOrder_.size()) {
        accessOrder_[static_cast<size_t>(frameId)] = 0u;
    }
}

void LRUPolicy::reset() {
    accessOrder_.clear();
    accessSeq_ = 0;
}

std::string LRUPolicy::name() const {
    return "LRU";
}

ReplacementPolicyType LRUPolicy::type() const {
    return ReplacementPolicyType::LRU;
}

// ============================================================================
// ClockPolicy — Segunda Chance / Relógio (Tanenbaum, Cap. 3.4.5)
// ============================================================================

int ClockPolicy::selectVictim(std::vector<FrameInfo>& frames,
                              uint64_t /*currentCycle*/) {
    if (frames.empty()) {
        return -1;
    }

    const size_t n = frames.size();
    clockHand_ %= n;

    // No máximo 2 voltas completas garantem encontrar uma vítima se existir algum quadro ocupado:
    // 1ª volta limpa bits referenced == true; 2ª volta encontra o primeiro ocupado com referenced == false.
    const size_t maxSteps = n * 2u;
    for (size_t step = 0; step < maxSteps; ++step) {
        const size_t idx = clockHand_;
        clockHand_ = (clockHand_ + 1u) % n;

        if (!frames[idx].occupied) {
            continue;
        }

        if (frames[idx].referenced) {
            frames[idx].referenced = false;
        } else {
            return static_cast<int>(idx);
        }
    }

    return -1;
}

void ClockPolicy::onPageLoad(int /*frameId*/, uint64_t /*currentCycle*/) {
    // O bit referenced é mantido em FrameInfo/PageTableEntry pela MMU.
}

void ClockPolicy::onPageAccess(int /*frameId*/, uint64_t /*currentCycle*/) {
    // O bit referenced é atualizado em FrameInfo/PageTableEntry pela MMU.
}

void ClockPolicy::onFrameReleased(int /*frameId*/) {
    // O ponteiro circular clockHand_ permanece avançando normalmente.
}

void ClockPolicy::reset() {
    clockHand_ = 0;
}

std::string ClockPolicy::name() const {
    return "CLOCK";
}

ReplacementPolicyType ClockPolicy::type() const {
    return ReplacementPolicyType::CLOCK;
}

// ============================================================================
// Factory
// ============================================================================

std::unique_ptr<IReplacementPolicy> createReplacementPolicy(ReplacementPolicyType type) {
    switch (type) {
        case ReplacementPolicyType::FIFO:
            return std::make_unique<FIFOPolicy>();
        case ReplacementPolicyType::LRU:
            return std::make_unique<LRUPolicy>();
        case ReplacementPolicyType::CLOCK:
            return std::make_unique<ClockPolicy>();
    }
    throw std::invalid_argument("createReplacementPolicy - Politica de substituicao desconhecida.");
}
