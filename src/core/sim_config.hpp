#ifndef SIM_CONFIG_HPP
#define SIM_CONFIG_HPP

#include "../defines.hpp"
#include <cstdint>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Configuração Global da Simulação Multicore (SimConfig)
 * ============================================================================
 * Centraliza todos os parâmetros configuráveis via linha de comando (CLI) ou
 * testes programáticos, garantindo reprodutibilidade determinística.
 */
struct SimConfig {
    // --- Parâmetros de Arquitetura e Escalonamento ---
    uint32_t numCores              = DEFAULT_NUM_CORES;             ///< Número de núcleos SMP (ex.: 1, 2, 4, 8)
    SchedulingPolicy schedPolicy   = SchedulingPolicy::FCFS;        ///< Política de escalonamento
    ExecutionMode execMode         = ExecutionMode::NON_PREEMPTIVE; ///< Modo de execução (não preemptivo / preemptivo)
    uint32_t quantum               = DEFAULT_QUANTUM;               ///< Fatia de tempo em ciclos RUNNING (modo preemptivo)
    bool agingEnabled              = true;                          ///< Ativa aging na política PRIORITY preemptiva
    uint32_t agingInterval         = DEFAULT_AGING_INTERVAL;        ///< Intervalo (ciclos em READY) para melhorar prioridade
    uint32_t contextSwitchCost     = DEFAULT_CONTEXT_SWITCH_CYCLES; ///< Custo em ciclos de cada troca de contexto

    // --- Parâmetros do Subsistema de Memória (Modelo Tanenbaum) ---
    ReplacementPolicyType memPolicy = ReplacementPolicyType::LRU;    ///< Política de substituição de páginas (FIFO/LRU/CLOCK)
    uint32_t numFrames              = 64;                            ///< Tamanho do pool compartilhado de quadros físicos (M)
    uint32_t offsetBits             = DEFAULT_OFFSET_BITS;           ///< Bits de deslocamento interno (padrão 4 -> 16 palavras/bloco)
    uint32_t pageFaultCost          = DEFAULT_PAGE_FAULT_CYCLES;     ///< Latência de swap-in (ciclos de MEM_STALL)
    uint32_t writeBackCost          = DEFAULT_WRITE_BACK_CYCLES;     ///< Latência extra para write-back de página suja

    // --- Entrada, Saída e Modos Auxiliares ---
    std::vector<std::string> batchFiles;                             ///< Lista fixa de arquivos de job carregados em t=0
    std::string outputDir;                                           ///< Diretório de saída para CSVs/output.dat (vazio = padrão)
    bool traceEnabled              = false;                          ///< Gera timeline.csv (Diagrama de Gantt) quando true
    bool legacyMode                = false;                          ///< Executa o BatchManager single-core original do baseline
    bool selfCheckEnabled          = false;                          ///< Valida o estado final contra o baseline single-core original (CPU legada + RAM linear)
    bool appendSummary             = false;                          ///< Anexa linha ao summary.csv existente em vez de sobrescrever
    uint64_t maxCyclesPerJob       = DEFAULT_MAX_CYCLES_PER_JOB;     ///< Limite de segurança contra loops infinitos

    /** Retorna o tamanho do bloco lógico/físico em palavras de 16 bits (2^offsetBits). */
    uint32_t blockSize() const noexcept {
        return 1u << offsetBits;
    }

    /** Retorna o número máximo de quadros de usuário suportados pela RAM física. */
    uint32_t maxSupportedFrames() const noexcept {
        return (TAM_RAM - OS_RESERVED_MEM) / blockSize();
    }
};

#endif // SIM_CONFIG_HPP
