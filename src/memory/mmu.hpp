#ifndef MMU_HPP
#define MMU_HPP

#include "../defines.hpp"
#include "memory_bus.hpp"
#include "page_table.hpp"
#include "replacement_policy.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct ProcessControlBlock;

/**
 * ============================================================================
 * @brief Estatísticas Globais da Unidade de Gerenciamento de Memória (MMUStats)
 * ============================================================================
 */
struct MMUStats {
    uint64_t totalReads       = 0; ///< Total de leituras (fetch + LOAD)
    uint64_t totalWrites      = 0; ///< Total de escritas (STORE)
    uint64_t pageHits         = 0; ///< Total de acessos resolvidos diretamente na RAM
    uint64_t pageFaults       = 0; ///< Total de faltas de página
    uint64_t swapOuts         = 0; ///< Total de páginas vítimas removidas da RAM
    uint64_t dirtyWriteBacks  = 0; ///< Total de write-backs de vítimas sujas para o swapImage
    uint64_t protectionErrors = 0; ///< Total de violações de proteção detectadas

    /** Retorna a taxa de acerto (Hit Rate) em percentual [0..100]. */
    double hitRatePercent() const noexcept {
        uint64_t total = pageHits + pageFaults;
        if (total == 0) {
            return 0.0;
        }
        return (100.0 * static_cast<double>(pageHits)) / static_cast<double>(total);
    }
};

/**
 * ============================================================================
 * @brief Unidade de Gerenciamento de Memória — Modelo Tanenbaum (MMU)
 * ============================================================================
 * Implementa o barramento unificado de memória compartilhada pelos `n` núcleos:
 *
 * 1. Palavra e Fatiamento de Bits (16 bits):
 *    - Padrão (`offsetBits = 4`): `[15:4] bloco lógico (12 bits)` | `[3:0] offset (4 bits)`
 *    - `blockSize = 1 << offsetBits` (padrão: 16 palavras por bloco)
 *    - `offsetMask = (1 << offsetBits) - 1` (padrão: 0x000F)
 *    - `addrFisico = OS_RESERVED_MEM (512) + frameId * blockSize + offset`
 *
 * 2. Proteção de Memória (Isolamento + Segmentação Lógica):
 *    - Área do SO `[0x0000..0x01FF]` (0..511) é estritamente protegida: nenhum
 *      quadro de usuário pode ser mapeado nessa faixa.
 *    - Isolamento entre processos: cada processo só acessa entradas de sua
 *      própria `PageTable` dentro de `[0, pcb.logicalMemSize)`.
 *    - **REGRA CRÍTICA `.text` vs `.data` (NÍVEL DE PALAVRA):**
 *      Nos jobs compactos do baseline (`job1_soma.txt`, `job2_vetor.txt`,
 *      `job3_loop.txt`), `.text` ocupa `0x00..0x08` e `.data` ocupa `0x0A..0x0F`,
 *      ambos dentro do bloco lógico 0 (`0x00..0x0F`). Logo, a proteção contra
 *      escrita em código DEVE testar `logicalAddr < pcb.codeSize` (nível de
 *      palavra), gerando `protectionError = true` apenas se tentar sobrescrever
 *      uma instrução — NUNCA bloqueando a página 0 inteira!
 *
 * 3. Substituição e Write-Back:
 *    - Pool global compartilhado de `M` quadros físicos (`numFrames`), com
 *      políticas FIFO, LRU e Clock (Segunda Chance).
 *    - Page Hit: `cycles = 1, stallCycles = 0`.
 *    - Page Fault (quadro livre ou vítima limpa): `cycles = 1, stallCycles = pageFaultCost`.
 *    - Page Fault (vítima suja): grava vítima no `swapImage` do dono, incrementa
 *      `swapOuts` e `dirtyWriteBacks`, e retorna `stallCycles = pageFaultCost + writeBackCost`.
 *    - Ao encerrar um processo (`releaseProcessFrames`), páginas sujas são
 *      sincronizadas de volta ao `swapImage` para preservar os resultados finais
 *      (permitindo `readLogicalDirect` e self-check), SEM contabilizar esse flush
 *      de encerramento como `swapOuts`/`dirtyWriteBacks` de falta de página.
 */
class MMU : public IMemoryBus {
private:
    std::vector<uint16_t> ram_;                            ///< RAM física unificada (65.536 palavras)
    uint32_t numFrames_;                                   ///< Número de quadros no pool compartilhado (M)
    uint32_t offsetBits_;                                  ///< Quantidade de bits de deslocamento interno
    uint32_t blockSize_;                                   ///< Palavras por bloco (2^offsetBits)
    uint16_t offsetMask_;                                  ///< Máscara binária do deslocamento
    uint32_t pageFaultCost_;                               ///< Latência de swap-in (ciclos)
    uint32_t writeBackCost_;                               ///< Latência adicional de write-back (ciclos)
    std::vector<FrameInfo> frames_;                        ///< Metadados dos M quadros físicos
    std::unique_ptr<IReplacementPolicy> replacementPolicy_; ///< Política de substituição ativa
    std::unordered_map<int, ProcessControlBlock*> processes_; ///< Mapa PID -> PCB registrado
    MMUStats stats_;                                       ///< Telemetria acumulada da MMU

    /** Procura um quadro livre no pool [0..numFrames_-1]; retorna -1 se cheio. */
    int findFreeFrame() const noexcept;

    /** Desaloja a página residente em `frameId`, fazendo write-back se `dirty`. */
    void evictFrame(int frameId, bool& outDirtyWriteBack);

    /** Carrega o bloco lógico `logicalBlock` do `swapImage` de `pcb` para `frameId`. */
    void loadPageFromSwap(ProcessControlBlock* pcb, uint16_t logicalBlock,
                          int frameId, uint64_t currentCycle);

public:
    /**
     * @brief Construtor da MMU.
     * @param numFrames     Quantidade de quadros físicos no pool (1..maxSupportedFrames).
     * @param policy        Política de substituição (FIFO, LRU ou CLOCK).
     * @param offsetBits    Bits de deslocamento (padrão 4 -> 16 palavras/bloco).
     * @param pageFaultCost Custo em ciclos de um page fault (padrão 20).
     * @param writeBackCost Custo adicional em ciclos para write-back de página suja (padrão 20).
     */
    explicit MMU(uint32_t numFrames = 64,
                 ReplacementPolicyType policy = ReplacementPolicyType::LRU,
                 uint32_t offsetBits = DEFAULT_OFFSET_BITS,
                 uint32_t pageFaultCost = DEFAULT_PAGE_FAULT_CYCLES,
                 uint32_t writeBackCost = DEFAULT_WRITE_BACK_CYCLES);

    // ========================================================================
    // --- Fatiamento de Bits e Tradução Lógico -> Físico (Tanenbaum) ---
    // ========================================================================

    /** Extrai os bits mais significativos (número do bloco lógico). */
    uint16_t extractBlock(uint16_t logicalAddr) const noexcept {
        return static_cast<uint16_t>(logicalAddr >> offsetBits_);
    }

    /** Extrai os bits menos significativos (deslocamento interno no bloco). */
    uint16_t extractOffset(uint16_t logicalAddr) const noexcept {
        return static_cast<uint16_t>(logicalAddr & offsetMask_);
    }

    /** Calcula o endereço físico na RAM unificada, sempre acima da área do SO. */
    uint32_t computePhysicalAddress(int frameId, uint16_t offset) const noexcept {
        return static_cast<uint32_t>(OS_RESERVED_MEM) +
               static_cast<uint32_t>(frameId) * blockSize_ +
               static_cast<uint32_t>(offset);
    }

    /** Verifica se um endereço físico cai dentro da área reservada do SO [0..511]. */
    static bool isAddressInOSArea(uint32_t physicalAddr) noexcept {
        return physicalAddr < static_cast<uint32_t>(OS_RESERVED_MEM);
    }

    // ========================================================================
    // --- Registro e Ciclo de Vida de Processos na MMU ---
    // ========================================================================

    /** Registra o PCB de um processo para permitir tradução de endereços e swap. */
    void registerProcess(ProcessControlBlock* pcb);

    /** Remove o registro do PCB da tabela interna da MMU (mantém swapImage no PCB). */
    void unregisterProcess(int pid);

    /**
     * @brief Libera todos os quadros físicos ocupados pelo processo `pid`.
     * @param pid            Identificador do processo.
     * @param writeBackDirty Se true (padrão), copia páginas sujas para `swapImage`
     *                       antes de liberar os quadros (preserva estado final para
     *                       `readLogicalDirect` e self-check, sem somar penalidade de fault).
     */
    void releaseProcessFrames(int pid, bool writeBackDirty = true);

    // ========================================================================
    // --- Interface IMemoryBus (Leitura / Escrita pelo Núcleo) ---
    // ========================================================================

    MemoryAccessResult read(int pid, uint16_t logicalAddr,
                            bool isFetch, uint64_t currentCycle) override;

    MemoryAccessResult write(int pid, uint16_t logicalAddr,
                             uint16_t value, uint64_t currentCycle) override;

    // ========================================================================
    // --- Inspeção Direta (Self-Check / Testes) e Telemetria ---
    // ========================================================================

    /**
     * @brief Lê o valor atual de um endereço lógico do processo `pid` sem gerar
     * page fault nem alterar estatísticas (consulta RAM se presente, ou `swapImage`).
     * Funciona inclusive após `releaseProcessFrames(pid)`.
     */
    uint16_t readLogicalDirect(int pid, uint16_t logicalAddr) const;

    /** Lê diretamente uma palavra da RAM física (uso em testes/diagnóstico). */
    uint16_t readPhysicalDirect(uint32_t physicalAddr) const;

    /** Reinicia a RAM, os quadros físicos, a política e todas as estatísticas. */
    void reset();

    const MMUStats& getStats() const noexcept { return stats_; }
    uint32_t getNumFrames() const noexcept { return numFrames_; }
    uint32_t getOffsetBits() const noexcept { return offsetBits_; }
    uint32_t getBlockSize() const noexcept { return blockSize_; }
    uint16_t getOffsetMask() const noexcept { return offsetMask_; }
    uint32_t getPageFaultCost() const noexcept { return pageFaultCost_; }
    uint32_t getWriteBackCost() const noexcept { return writeBackCost_; }
    const std::vector<FrameInfo>& getFrames() const noexcept { return frames_; }
    const std::vector<uint16_t>& getRAM() const noexcept { return ram_; }
    std::string getPolicyName() const;
};

#endif // MMU_HPP
