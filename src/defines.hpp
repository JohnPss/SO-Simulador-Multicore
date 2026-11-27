#ifndef DEFINES_HPP
#define DEFINES_HPP

#include <cstdint>

// ============================================================================
// Conjunto de Instruções (ISA RISC 16-bits) — Baseline Preservado
// ============================================================================
enum Opcodes {
    OP_LOAD  = 0x1, // Traz dado da Memória -> Registrador
    OP_ADD   = 0x2, // Soma
    OP_STORE = 0x3, // Salva Registrador -> Memória
    OP_SUB   = 0x4, // Subtração
    OP_AND   = 0x5, // Lógica AND
    OP_OR    = 0x6, // Lógica OR
    OP_BEQ   = 0x7, // Branch if Equal
    OP_JUMP  = 0x8, // Salto incondicional
    OP_HALT  = 0xF  // Fim do job
};

// ============================================================================
// Constantes da Memória Física — Baseline Preservado
// ============================================================================
const uint32_t TAM_RAM         = 65536; // 65.536 palavras de 16 bits
const uint16_t OS_RESERVED_MEM = 512;   // Primeiros 512 endereços [0x0000..0x01FF] reservados ao SO

// ============================================================================
// Constantes Padrão do Simulador Multicore & Memória Tanenbaum
// ============================================================================
constexpr uint32_t DEFAULT_NUM_CORES             = 4;
constexpr uint32_t DEFAULT_OFFSET_BITS           = 4;  // 12 bits de bloco + 4 bits de deslocamento
constexpr uint32_t DEFAULT_BLOCK_SIZE            = (1u << DEFAULT_OFFSET_BITS); // 16 palavras/bloco
constexpr uint32_t DEFAULT_CONTEXT_SWITCH_CYCLES = 4;  // 2 ciclos save + 2 ciclos restore/PTBR
constexpr uint32_t DEFAULT_PAGE_FAULT_CYCLES     = 20; // Penalidade de swap-in de 1 bloco
constexpr uint32_t DEFAULT_WRITE_BACK_CYCLES     = 20; // Penalidade adicional para vítima suja (dirty)
constexpr uint32_t DEFAULT_QUANTUM               = 15; // Quantum padrão no modo preemptivo (ciclos)
constexpr uint32_t DEFAULT_AGING_INTERVAL        = 30; // Ciclos em READY para promover effectivePriority
constexpr int      DEFAULT_PRIORITY              = 3;  // Prioridade intermediária padrão
constexpr int      MIN_PRIORITY                  = 1;  // 1 = prioridade mais alta
constexpr int      MAX_PRIORITY                  = 5;  // 5 = prioridade mais baixa
constexpr uint32_t MAX_USER_FRAMES               = (TAM_RAM - OS_RESERVED_MEM) / DEFAULT_BLOCK_SIZE; // 4064 quadros
constexpr uint64_t DEFAULT_MAX_CYCLES_PER_JOB    = 1000000; // Limite de segurança contra loop infinito

// ============================================================================
// Políticas de Escalonamento, Modo de Execução e Substituição de Páginas
// ============================================================================
enum class SchedulingPolicy {
    FCFS,     // First-Come, First-Served
    SJN,      // Shortest Job Next (SRTN com quantum no modo preemptivo)
    RR,       // Round Robin
    PRIORITY  // Escalonamento por Prioridade (com Aging no modo preemptivo)
};

enum class ExecutionMode {
    NON_PREEMPTIVE, // Tarefas executam até o término (HALT) sem interrupções
    PREEMPTIVE      // Tarefas respeitam quantum e sofrem troca de contexto
};

enum class ReplacementPolicyType {
    FIFO,  // First-In, First-Out
    LRU,   // Least Recently Used
    CLOCK  // Segunda Chance / Relógio (Tanenbaum)
};

// ============================================================================
// Conversores Canônicos para Logs, CSV e CLI
// ============================================================================
inline const char* schedulingPolicyToString(SchedulingPolicy policy) noexcept {
    switch (policy) {
        case SchedulingPolicy::FCFS:     return "FCFS";
        case SchedulingPolicy::SJN:      return "SJN";
        case SchedulingPolicy::RR:       return "RR";
        case SchedulingPolicy::PRIORITY: return "PRIORITY";
    }
    return "UNKNOWN";
}

inline const char* executionModeToString(ExecutionMode mode) noexcept {
    switch (mode) {
        case ExecutionMode::NON_PREEMPTIVE: return "NON_PREEMPTIVE";
        case ExecutionMode::PREEMPTIVE:     return "PREEMPTIVE";
    }
    return "UNKNOWN";
}

inline const char* replacementPolicyToString(ReplacementPolicyType policy) noexcept {
    switch (policy) {
        case ReplacementPolicyType::FIFO:  return "FIFO";
        case ReplacementPolicyType::LRU:   return "LRU";
        case ReplacementPolicyType::CLOCK: return "CLOCK";
    }
    return "UNKNOWN";
}

#endif // DEFINES_HPP
