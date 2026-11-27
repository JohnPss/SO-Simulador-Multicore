#ifndef MEMORY_BUS_HPP
#define MEMORY_BUS_HPP

#include <cstdint>
#include <string>

/**
 * ============================================================================
 * @brief Resultado de um Acesso ao Barramento de Memória (MemoryAccessResult)
 * ============================================================================
 * Retornado pela MMU (ou mock de teste) a cada leitura/escrita da CPU.
 *
 * Convenção de ciclos (contrato congelado):
 * - `cycles`      : custo base de acesso à RAM (sempre 1 para acesso válido).
 * - `stallCycles` : penalidade adicional de memória virtual:
 *                   0 em Page Hit;
 *                   `pageFaultCost` em Page Fault com quadro livre/vítima limpa;
 *                   `pageFaultCost + writeBackCost` em Page Fault com vítima suja.
 * - O total de ciclos do acesso é `cycles + stallCycles`.
 */
struct MemoryAccessResult {
    uint16_t value          = 0;     ///< Palavra de 16 bits lida (ou valor escrito)
    uint32_t cycles         = 1;     ///< Ciclos base de execução do acesso (1 em acesso válido)
    uint32_t stallCycles    = 0;     ///< Ciclos adicionais de MEM_STALL (page fault + write-back)
    bool pageFault          = false; ///< true se ocorreu falta de página neste acesso
    bool dirtyWriteBack     = false; ///< true se a substituição exigiu write-back de página suja
    bool protectionError    = false; ///< true se violou proteção (.text, área SO ou fora dos limites)
    std::string errorMessage;        ///< Mensagem diagnóstica detalhada em caso de protectionError
};

/**
 * ============================================================================
 * @brief Interface Pura do Barramento de Memória (IMemoryBus)
 * ============================================================================
 * Desacopla a CPU/ControlUnit da implementação concreta de memória (MMU
 * paginada Tanenbaum ou mocks para testes unitários).
 *
 * Todos os endereços recebidos nesta interface são ENDEREÇOS LÓGICOS do
 * processo identificado por `pid` (sem soma prévia de OS_RESERVED_MEM).
 */
class IMemoryBus {
public:
    virtual ~IMemoryBus() = default;

    /**
     * @brief Lê uma palavra de 16 bits do espaço lógico do processo `pid`.
     * @param pid          Identificador do processo solicitante.
     * @param logicalAddr  Endereço lógico de 16 bits (bloco + deslocamento).
     * @param isFetch      true se for busca de instrução (.text), false se for LOAD (.data).
     * @param currentCycle Ciclo global atual da simulação (para LRU/FIFO/telemetria).
     */
    virtual MemoryAccessResult read(int pid, uint16_t logicalAddr,
                                    bool isFetch, uint64_t currentCycle) = 0;

    /**
     * @brief Escreve uma palavra de 16 bits no espaço lógico do processo `pid`.
     * @param pid          Identificador do processo solicitante.
     * @param logicalAddr  Endereço lógico de 16 bits (bloco + deslocamento).
     * @param value        Palavra de 16 bits a ser armazenada.
     * @param currentCycle Ciclo global atual da simulação.
     */
    virtual MemoryAccessResult write(int pid, uint16_t logicalAddr,
                                     uint16_t value, uint64_t currentCycle) = 0;
};

#endif // MEMORY_BUS_HPP
