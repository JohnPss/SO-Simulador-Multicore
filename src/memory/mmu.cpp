#include "mmu.hpp"
#include "../scheduler/pcb.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

std::string formatHex16(uint16_t val) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << val;
    return oss.str();
}

} // namespace

// ============================================================================
// Construtor
// ============================================================================

MMU::MMU(uint32_t numFrames,
         ReplacementPolicyType policy,
         uint32_t offsetBits,
         uint32_t pageFaultCost,
         uint32_t writeBackCost)
    : ram_(TAM_RAM, 0),
      numFrames_(numFrames),
      offsetBits_(offsetBits),
      blockSize_(0),
      offsetMask_(0),
      pageFaultCost_(pageFaultCost),
      writeBackCost_(writeBackCost),
      frames_(),
      replacementPolicy_(createReplacementPolicy(policy)),
      processes_(),
      stats_{} {
    if (offsetBits_ >= 16u) {
        throw std::invalid_argument(
            "MMU - offsetBits invalido (deve estar em [0..15]): " +
            std::to_string(offsetBits_));
    }

    blockSize_ = (1u << offsetBits_);
    offsetMask_ = static_cast<uint16_t>(blockSize_ - 1u);

    const uint32_t maxSupportedFrames =
        (TAM_RAM - static_cast<uint32_t>(OS_RESERVED_MEM)) / blockSize_;
    if (numFrames_ == 0u || numFrames_ > maxSupportedFrames) {
        throw std::invalid_argument(
            "MMU - numFrames fora do intervalo valido [1.." +
            std::to_string(maxSupportedFrames) + "]: " +
            std::to_string(numFrames_));
    }

    frames_.resize(numFrames_);
    for (uint32_t i = 0; i < numFrames_; ++i) {
        frames_[i] = FrameInfo{};
        frames_[i].frameId = static_cast<int>(i);
    }
}

// ============================================================================
// Auxiliares Privados
// ============================================================================

int MMU::findFreeFrame() const noexcept {
    for (uint32_t i = 0; i < numFrames_; ++i) {
        if (!frames_[i].occupied) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void MMU::evictFrame(int frameId, bool& outDirtyWriteBack) {
    outDirtyWriteBack = false;
    if (frameId < 0 || static_cast<uint32_t>(frameId) >= numFrames_) {
        throw std::out_of_range(
            "MMU::evictFrame - frameId fora dos limites: " + std::to_string(frameId));
    }

    FrameInfo& frame = frames_[static_cast<size_t>(frameId)];
    if (!frame.occupied) {
        return;
    }

    ProcessControlBlock* ownerPcb = nullptr;
    auto it = processes_.find(frame.ownerPid);
    if (it != processes_.end()) {
        ownerPcb = it->second;
    }

    // Se a página vítima foi modificada (dirty == true), realiza write-back no swapImage do dono
    if (frame.dirty) {
        outDirtyWriteBack = true;
        if (ownerPcb != nullptr) {
            const uint32_t logicalBase =
                static_cast<uint32_t>(frame.logicalBlock) * blockSize_;
            const uint32_t physBase = computePhysicalAddress(frameId, 0);
            for (uint32_t offset = 0; offset < blockSize_; ++offset) {
                const uint32_t logicalAddr = logicalBase + offset;
                if (logicalAddr < ownerPcb->swapImage.size()) {
                    ownerPcb->swapImage[logicalAddr] = ram_[physBase + offset];
                }
            }
            ownerPcb->dirtyWriteBacks++;
        }
        stats_.dirtyWriteBacks++;
    }

    // Invalida a entrada correspondente na PageTable do processo proprietário
    if (ownerPcb != nullptr) {
        if (ownerPcb->pageTable.hasPage(frame.logicalBlock)) {
            PageTableEntry& victimPte = ownerPcb->pageTable.getEntry(frame.logicalBlock);
            victimPte.frameId    = -1;
            victimPte.present    = false;
            victimPte.dirty      = false;
            victimPte.referenced = false;
        }
        ownerPcb->swapOuts++;
    }
    stats_.swapOuts++;

    replacementPolicy_->onFrameReleased(frameId);

    frame.occupied        = false;
    frame.ownerPid        = -1;
    frame.logicalBlock    = 0;
    frame.dirty           = false;
    frame.referenced      = false;
    frame.loadedCycle     = 0;
    frame.lastAccessCycle = 0;
}

void MMU::loadPageFromSwap(ProcessControlBlock* pcb, uint16_t logicalBlock,
                           int frameId, uint64_t currentCycle) {
    if (pcb == nullptr) {
        throw std::invalid_argument("MMU::loadPageFromSwap - PCB nulo.");
    }
    if (frameId < 0 || static_cast<uint32_t>(frameId) >= numFrames_) {
        throw std::out_of_range(
            "MMU::loadPageFromSwap - frameId fora dos limites: " +
            std::to_string(frameId));
    }

    const uint32_t logicalBase = static_cast<uint32_t>(logicalBlock) * blockSize_;
    const uint32_t physBase    = computePhysicalAddress(frameId, 0);

    for (uint32_t offset = 0; offset < blockSize_; ++offset) {
        const uint32_t logicalAddr = logicalBase + offset;
        const uint16_t word =
            (logicalAddr < pcb->swapImage.size()) ? pcb->swapImage[logicalAddr] : 0u;
        ram_[physBase + offset] = word;
    }

    FrameInfo& frame      = frames_[static_cast<size_t>(frameId)];
    frame.frameId         = frameId;
    frame.occupied        = true;
    frame.ownerPid        = pcb->pid;
    frame.logicalBlock    = logicalBlock;
    frame.dirty           = false;
    frame.referenced      = true;
    frame.loadedCycle     = currentCycle;
    frame.lastAccessCycle = currentCycle;

    PageTableEntry& pte = pcb->pageTable.getEntry(logicalBlock);
    pte.frameId         = frameId;
    pte.present         = true;
    pte.dirty           = false;
    pte.referenced      = true;
    pte.loadedCycle     = currentCycle;
    pte.lastAccessCycle = currentCycle;

    replacementPolicy_->onPageLoad(frameId, currentCycle);
}

// ============================================================================
// Registro e Ciclo de Vida de Processos
// ============================================================================

void MMU::registerProcess(ProcessControlBlock* pcb) {
    if (pcb == nullptr) {
        throw std::invalid_argument("MMU::registerProcess - PCB nulo.");
    }

    // Garante que swapImage cubra todo o espaço lógico declarado pelo PCB
    if (pcb->swapImage.size() < pcb->logicalMemSize) {
        pcb->swapImage.resize(pcb->logicalMemSize, 0u);
    }

    // Inicializa a PageTable se o chamador ainda não a dimensionou
    if (pcb->pageTable.empty() && pcb->logicalMemSize > 0u) {
        const size_t numPages =
            (static_cast<size_t>(pcb->logicalMemSize) + blockSize_ - 1u) / blockSize_;
        pcb->pageTable.resize(numPages);
        for (size_t p = 0; p < numPages; ++p) {
            const size_t blockEnd = (p + 1u) * static_cast<size_t>(blockSize_);
            pcb->pageTable.getEntry(static_cast<uint16_t>(p)).isCode =
                (blockEnd <= static_cast<size_t>(pcb->codeSize));
        }
    }

    processes_[pcb->pid] = pcb;
}

void MMU::unregisterProcess(int pid) {
    releaseProcessFrames(pid, true);
    processes_.erase(pid);
}

void MMU::releaseProcessFrames(int pid, bool writeBackDirty) {
    ProcessControlBlock* pcb = nullptr;
    auto it = processes_.find(pid);
    if (it != processes_.end()) {
        pcb = it->second;
    }

    for (uint32_t i = 0; i < numFrames_; ++i) {
        FrameInfo& frame = frames_[i];
        if (!frame.occupied || frame.ownerPid != pid) {
            continue;
        }

        // Flush de encerramento: preserva resultados finais em swapImage sem contabilizar
        // swapOuts/dirtyWriteBacks (que medem apenas pressão de memória durante a execução).
        if (writeBackDirty && frame.dirty && pcb != nullptr) {
            const uint32_t logicalBase =
                static_cast<uint32_t>(frame.logicalBlock) * blockSize_;
            const uint32_t physBase = computePhysicalAddress(static_cast<int>(i), 0);
            for (uint32_t offset = 0; offset < blockSize_; ++offset) {
                const uint32_t logicalAddr = logicalBase + offset;
                if (logicalAddr < pcb->swapImage.size()) {
                    pcb->swapImage[logicalAddr] = ram_[physBase + offset];
                }
            }
        }

        if (pcb != nullptr && pcb->pageTable.hasPage(frame.logicalBlock)) {
            PageTableEntry& pte = pcb->pageTable.getEntry(frame.logicalBlock);
            pte.frameId    = -1;
            pte.present    = false;
            pte.dirty      = false;
            pte.referenced = false;
        }

        replacementPolicy_->onFrameReleased(static_cast<int>(i));

        frame.occupied        = false;
        frame.ownerPid        = -1;
        frame.logicalBlock    = 0;
        frame.dirty           = false;
        frame.referenced      = false;
        frame.loadedCycle     = 0;
        frame.lastAccessCycle = 0;
    }

    if (pcb != nullptr) {
        pcb->pageTable.invalidateAll();
    }
}

// ============================================================================
// Interface IMemoryBus (Leitura e Escrita)
// ============================================================================

MemoryAccessResult MMU::read(int pid, uint16_t logicalAddr,
                             bool isFetch, uint64_t currentCycle) {
    MemoryAccessResult res;

    auto it = processes_.find(pid);
    if (it == processes_.end() || it->second == nullptr) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::read - Processo nao registrado (PID=" +
                              std::to_string(pid) + ").";
        return res;
    }

    ProcessControlBlock* pcb = it->second;

    if (logicalAddr >= pcb->logicalMemSize) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::read - Endereco logico " + formatHex16(logicalAddr) +
                              " fora dos limites do processo PID=" + std::to_string(pid) +
                              " (logicalMemSize=" + std::to_string(pcb->logicalMemSize) + ").";
        return res;
    }

    if (isFetch && logicalAddr >= pcb->codeSize) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::read - Violacao NX: tentativa de fetch fora de .text em " +
                              formatHex16(logicalAddr) + " (codeSize=" +
                              std::to_string(pcb->codeSize) + ", PID=" +
                              std::to_string(pid) + ").";
        return res;
    }

    const uint16_t block  = extractBlock(logicalAddr);
    const uint16_t offset = extractOffset(logicalAddr);

    if (!pcb->pageTable.hasPage(block)) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::read - Bloco logico " + std::to_string(block) +
                              " fora da tabela de paginas do processo PID=" +
                              std::to_string(pid) + ".";
        return res;
    }

    stats_.totalReads++;
    PageTableEntry& pte = pcb->pageTable.getEntry(block);

    // --- PAGE HIT ---
    if (pte.present) {
        const int frameId = pte.frameId;
        const uint32_t physAddr = computePhysicalAddress(frameId, offset);
        if (isAddressInOSArea(physAddr) || physAddr >= ram_.size()) {
            stats_.protectionErrors++;
            res.cycles          = 0;
            res.protectionError = true;
            res.errorMessage    = "MMU::read - Endereco fisico invalido/area do SO.";
            return res;
        }

        res.value          = ram_[physAddr];
        res.cycles         = 1;
        res.stallCycles    = 0;
        res.pageFault      = false;
        res.dirtyWriteBack = false;

        pte.referenced                                     = true;
        pte.lastAccessCycle                                = currentCycle;
        frames_[static_cast<size_t>(frameId)].referenced      = true;
        frames_[static_cast<size_t>(frameId)].lastAccessCycle = currentCycle;

        replacementPolicy_->onPageAccess(frameId, currentCycle);

        stats_.pageHits++;
        pcb->pageHits++;
        return res;
    }

    // --- PAGE FAULT ---
    bool dirtyWB = false;
    int frameId = findFreeFrame();
    if (frameId < 0) {
        frameId = replacementPolicy_->selectVictim(frames_, currentCycle);
        if (frameId < 0) {
            stats_.protectionErrors++;
            res.cycles          = 0;
            res.protectionError = true;
            res.errorMessage    = "MMU::read - Falha ao selecionar quadro vitima.";
            return res;
        }

        // Mantém PageTableEntry::referenced sincronizado caso Clock tenha zerado bits
        if (replacementPolicy_->type() == ReplacementPolicyType::CLOCK) {
            for (const auto& f : frames_) {
                if (!f.occupied) {
                    continue;
                }
                auto ownerIt = processes_.find(f.ownerPid);
                if (ownerIt != processes_.end() && ownerIt->second != nullptr &&
                    ownerIt->second->pageTable.hasPage(f.logicalBlock)) {
                    ownerIt->second->pageTable.getEntry(f.logicalBlock).referenced =
                        f.referenced;
                }
            }
        }

        evictFrame(frameId, dirtyWB);
    }

    loadPageFromSwap(pcb, block, frameId, currentCycle);

    const uint32_t physAddr = computePhysicalAddress(frameId, offset);
    res.value          = ram_[physAddr];
    res.cycles         = 1;
    res.stallCycles    = pageFaultCost_ + (dirtyWB ? writeBackCost_ : 0u);
    res.pageFault      = true;
    res.dirtyWriteBack = dirtyWB;

    stats_.pageFaults++;
    pcb->pageFaults++;
    return res;
}

MemoryAccessResult MMU::write(int pid, uint16_t logicalAddr,
                              uint16_t value, uint64_t currentCycle) {
    MemoryAccessResult res;

    auto it = processes_.find(pid);
    if (it == processes_.end() || it->second == nullptr) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::write - Processo nao registrado (PID=" +
                              std::to_string(pid) + ").";
        return res;
    }

    ProcessControlBlock* pcb = it->second;

    if (logicalAddr >= pcb->logicalMemSize) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::write - Endereco logico " + formatHex16(logicalAddr) +
                              " fora dos limites do processo PID=" + std::to_string(pid) +
                              " (logicalMemSize=" + std::to_string(pcb->logicalMemSize) + ").";
        return res;
    }

    // PROTEÇÃO CRÍTICA .text vs .data (NÍVEL DE PALAVRA):
    // Nunca bloqueia o bloco 0 inteiro com base em isCode, pois jobs compactos do baseline
    // compartilham o bloco 0 entre .text [0..codeSize-1] e .data [codeSize..15].
    if (logicalAddr < pcb->codeSize) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::write - Violacao de protecao: tentativa de escrita no segmento .text em " +
                              formatHex16(logicalAddr) + " (codeSize=" +
                              std::to_string(pcb->codeSize) + ", PID=" +
                              std::to_string(pid) + ").";
        return res;
    }

    const uint16_t block  = extractBlock(logicalAddr);
    const uint16_t offset = extractOffset(logicalAddr);

    if (!pcb->pageTable.hasPage(block)) {
        stats_.protectionErrors++;
        res.cycles          = 0;
        res.protectionError = true;
        res.errorMessage    = "MMU::write - Bloco logico " + std::to_string(block) +
                              " fora da tabela de paginas do processo PID=" +
                              std::to_string(pid) + ".";
        return res;
    }

    stats_.totalWrites++;
    PageTableEntry& pte = pcb->pageTable.getEntry(block);

    // --- PAGE HIT ---
    if (pte.present) {
        const int frameId = pte.frameId;
        const uint32_t physAddr = computePhysicalAddress(frameId, offset);
        if (isAddressInOSArea(physAddr) || physAddr >= ram_.size()) {
            stats_.protectionErrors++;
            res.cycles          = 0;
            res.protectionError = true;
            res.errorMessage    = "MMU::write - Endereco fisico invalido/area do SO.";
            return res;
        }

        ram_[physAddr] = value;

        pte.dirty                                          = true;
        pte.referenced                                     = true;
        pte.lastAccessCycle                                = currentCycle;
        frames_[static_cast<size_t>(frameId)].dirty           = true;
        frames_[static_cast<size_t>(frameId)].referenced      = true;
        frames_[static_cast<size_t>(frameId)].lastAccessCycle = currentCycle;

        replacementPolicy_->onPageAccess(frameId, currentCycle);

        stats_.pageHits++;
        pcb->pageHits++;

        res.value          = value;
        res.cycles         = 1;
        res.stallCycles    = 0;
        res.pageFault      = false;
        res.dirtyWriteBack = false;
        return res;
    }

    // --- PAGE FAULT ---
    bool dirtyWB = false;
    int frameId = findFreeFrame();
    if (frameId < 0) {
        frameId = replacementPolicy_->selectVictim(frames_, currentCycle);
        if (frameId < 0) {
            stats_.protectionErrors++;
            res.cycles          = 0;
            res.protectionError = true;
            res.errorMessage    = "MMU::write - Falha ao selecionar quadro vitima.";
            return res;
        }

        if (replacementPolicy_->type() == ReplacementPolicyType::CLOCK) {
            for (const auto& f : frames_) {
                if (!f.occupied) {
                    continue;
                }
                auto ownerIt = processes_.find(f.ownerPid);
                if (ownerIt != processes_.end() && ownerIt->second != nullptr &&
                    ownerIt->second->pageTable.hasPage(f.logicalBlock)) {
                    ownerIt->second->pageTable.getEntry(f.logicalBlock).referenced =
                        f.referenced;
                }
            }
        }

        evictFrame(frameId, dirtyWB);
    }

    loadPageFromSwap(pcb, block, frameId, currentCycle);

    const uint32_t physAddr = computePhysicalAddress(frameId, offset);
    ram_[physAddr] = value;

    pte.dirty                                 = true;
    frames_[static_cast<size_t>(frameId)].dirty = true;

    stats_.pageFaults++;
    pcb->pageFaults++;

    res.value          = value;
    res.cycles         = 1;
    res.stallCycles    = pageFaultCost_ + (dirtyWB ? writeBackCost_ : 0u);
    res.pageFault      = true;
    res.dirtyWriteBack = dirtyWB;
    return res;
}

// ============================================================================
// Inspeção Direta e Reset
// ============================================================================

uint16_t MMU::readLogicalDirect(int pid, uint16_t logicalAddr) const {
    auto it = processes_.find(pid);
    if (it == processes_.end() || it->second == nullptr) {
        throw std::out_of_range(
            "MMU::readLogicalDirect - Processo nao registrado (PID=" +
            std::to_string(pid) + ").");
    }

    const ProcessControlBlock* pcb = it->second;
    if (logicalAddr >= pcb->logicalMemSize) {
        throw std::out_of_range(
            "MMU::readLogicalDirect - Endereco logico fora dos limites: " +
            formatHex16(logicalAddr));
    }

    const uint16_t block  = extractBlock(logicalAddr);
    const uint16_t offset = extractOffset(logicalAddr);

    if (pcb->pageTable.hasPage(block)) {
        const PageTableEntry& pte = pcb->pageTable.getEntry(block);
        if (pte.present && pte.frameId >= 0 &&
            static_cast<uint32_t>(pte.frameId) < numFrames_) {
            const uint32_t physAddr = computePhysicalAddress(pte.frameId, offset);
            return ram_[physAddr];
        }
    }

    if (logicalAddr < pcb->swapImage.size()) {
        return pcb->swapImage[logicalAddr];
    }
    return 0u;
}

uint16_t MMU::readPhysicalDirect(uint32_t physicalAddr) const {
    if (physicalAddr >= ram_.size()) {
        throw std::out_of_range(
            "MMU::readPhysicalDirect - Endereco fisico fora dos limites: " +
            std::to_string(physicalAddr));
    }
    return ram_[physicalAddr];
}

void MMU::reset() {
    std::fill(ram_.begin(), ram_.end(), static_cast<uint16_t>(0));

    for (uint32_t i = 0; i < numFrames_; ++i) {
        frames_[i] = FrameInfo{};
        frames_[i].frameId = static_cast<int>(i);
    }

    for (auto& kv : processes_) {
        if (kv.second != nullptr) {
            kv.second->pageTable.invalidateAll();
        }
    }
    processes_.clear();

    if (replacementPolicy_) {
        replacementPolicy_->reset();
    }
    stats_ = MMUStats{};
}

std::string MMU::getPolicyName() const {
    return replacementPolicy_ ? replacementPolicy_->name() : "UNKNOWN";
}
