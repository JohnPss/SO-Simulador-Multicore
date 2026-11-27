#ifndef PAGE_TABLE_HPP
#define PAGE_TABLE_HPP

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Entrada da Tabela de Páginas (PageTableEntry)
 * ============================================================================
 * Descreve o mapeamento e os bits de controle (Tanenbaum) de um bloco lógico
 * pertencente ao espaço de endereçamento de um processo.
 *
 * NOTA CRÍTICA SOBRE PROTEÇÃO `.text` vs `.data`:
 * Em jobs compactos (como os 3 jobs do baseline), `.text` (ex.: 0x00..0x08) e
 * `.data` (ex.: 0x0A..0x0F) coexistem no bloco lógico 0 (0x00..0x0F).
 * Portanto, o campo `isCode` é metadado informativo de bloco; a verificação
 * efetiva de proteção contra escrita em código pela MMU DEVE ser feita no
 * nível de palavra (`logicalAddr < pcb.codeSize`), nunca bloqueando a página 0
 * inteira quando há variáveis `.data` após `codeSize`.
 */
struct PageTableEntry {
    int frameId              = -1;    ///< Índice do quadro físico [0..M-1], ou -1 se ausente
    bool present             = false; ///< Bit de presença (V): página carregada na RAM
    bool dirty               = false; ///< Bit de modificação (M/D): escrita pendente de write-back
    bool referenced          = false; ///< Bit de referência (R): acessada recentemente (Clock)
    uint64_t loadedCycle     = 0;     ///< Ciclo global em que entrou na RAM (FIFO)
    uint64_t lastAccessCycle = 0;     ///< Ciclo global do último acesso (LRU)
    bool isCode              = false; ///< Metadado: true se o bloco pertence exclusivamente a `.text`
};

/**
 * ============================================================================
 * @brief Tabela de Páginas por Processo (PageTable)
 * ============================================================================
 * Mantida dentro do PCB de cada processo. Indexada diretamente pelo número do
 * bloco lógico (`logicalBlock = logicalAddr >> offsetBits`).
 */
class PageTable {
private:
    std::vector<PageTableEntry> entries_;

public:
    explicit PageTable(size_t numPages = 0) : entries_(numPages) {}

    size_t size() const noexcept { return entries_.size(); }

    bool empty() const noexcept { return entries_.empty(); }

    void resize(size_t numPages) { entries_.assign(numPages, PageTableEntry{}); }

    void clear() noexcept { entries_.clear(); }

    bool hasPage(uint16_t logicalBlock) const noexcept {
        return static_cast<size_t>(logicalBlock) < entries_.size();
    }

    PageTableEntry& getEntry(uint16_t logicalBlock) {
        if (!hasPage(logicalBlock)) {
            throw std::out_of_range(
                "PageTable::getEntry - bloco logico fora dos limites: " +
                std::to_string(logicalBlock));
        }
        return entries_[logicalBlock];
    }

    const PageTableEntry& getEntry(uint16_t logicalBlock) const {
        if (!hasPage(logicalBlock)) {
            throw std::out_of_range(
                "PageTable::getEntry - bloco logico fora dos limites: " +
                std::to_string(logicalBlock));
        }
        return entries_[logicalBlock];
    }

    std::vector<PageTableEntry>& entries() noexcept { return entries_; }
    const std::vector<PageTableEntry>& entries() const noexcept { return entries_; }

    /** Invalida todas as entradas (usado ao encerrar/resetar um processo). */
    void invalidateAll() noexcept {
        for (auto& entry : entries_) {
            entry.frameId    = -1;
            entry.present    = false;
            entry.dirty      = false;
            entry.referenced = false;
        }
    }
};

#endif // PAGE_TABLE_HPP
