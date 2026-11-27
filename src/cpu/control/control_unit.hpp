#ifndef CONTROL_UNIT_HPP
#define CONTROL_UNIT_HPP

#include "../../defines.hpp"
#include "../../memory/memory_bus.hpp"
#include "../registers/register_bank.hpp"
#include "../ula/ula.hpp"
#include <cstdint>
#include <string>

/**
 * Layout de bits adotado na ISA RISC 16-bits:
 *   [15:12] opcode   | [11:8] regDest | [7:4] regF1 | [3:0] regF2
 *   Tipo I (LOAD/STORE/BEQ): [7:0] endereco (8 bits)
 *   JUMP (salto incondicional): [11:0] enderecoJump (12 bits)
 */
struct InstrucaoDecodificada {
    uint16_t opcode       = 0; ///< Bits [15:12] - Código da operação
    uint16_t regDest      = 0; ///< Bits [11:8]  - Registrador de destino (ou Fonte 1, em BEQ)
    uint16_t regF1        = 0; ///< Bits [7:4]   - Primeiro registrador fonte
    uint16_t regF2        = 0; ///< Bits [3:0]   - Segundo registrador fonte
    uint16_t endereco     = 0; ///< Bits [7:0]   - Endereço imediato (Tipo I: LOAD/STORE/BEQ)
    uint16_t enderecoJump = 0; ///< Bits [11:0]  - Endereço absoluto de destino (JUMP)
};

/**
 * ============================================================================
 * @brief Resultado de um Passo de Instrução via IMemoryBus (StepResult)
 * ============================================================================
 * Retornado por `ControlUnit::step(..., IMemoryBus&, ...)` e `CPU::step(...)`
 * no modo multicore (100% livre de estado global).
 *
 * Contabilização de ciclos (compatível com o baseline):
 * - ALU (ADD/SUB/AND/OR), BEQ, JUMP, HALT : `busyCycles = 1` (apenas fetch)
 * - LOAD, STORE                           : `busyCycles = 2` (fetch + dado)
 * - `stallCycles` acumula os ciclos adicionais de page fault / write-back
 *   ocorridos no fetch e/ou no acesso a dados desta instrução.
 */
struct StepResult {
    bool executed             = false; ///< true se a instrução completou sem erro
    bool halted               = false; ///< true se executou OP_HALT (ou já estava parada / sofreu erro)
    bool error                = false; ///< true se houve erro de proteção, opcode inválido ou registrador inválido
    std::string errorMessage;          ///< Descrição detalhada do erro, se `error == true`
    uint32_t busyCycles       = 0;     ///< Ciclos de execução útil (1 para ALU/desvio/HALT, 2 para LOAD/STORE)
    uint32_t stallCycles      = 0;     ///< Ciclos de MEM_STALL acumulados por page faults/write-backs
    uint32_t pageHits         = 0;     ///< Quantidade de page hits durante esta instrução
    uint32_t pageFaults       = 0;     ///< Quantidade de page faults durante esta instrução
    uint32_t dirtyWriteBacks  = 0;     ///< Quantidade de write-backs de páginas sujas durante esta instrução
};

/**
 * ============================================================================
 * @brief Unidade de Controle (UC) da CPU RISC 16-bits
 * ============================================================================
 * Orquestra o ciclo Fetch -> Decode -> Execute comandando o RegisterBank, a ULA
 * e o barramento de memória.
 *
 * Suporta dois modos de operação:
 * 1. Modo Legado (baseline): `step(regBank, ula)`, `fetch`, `execute` usam
 *    `LerMemoria`/`EscreverMemoria`, `+ OS_RESERVED_MEM` e `instExecutadas++`.
 * 2. Modo Multicore (`IMemoryBus`): `step(regBank, ula, memBus, pid, currentCycle)`
 *    usa endereços lógicos puros (sem `+ OS_RESERVED_MEM`), roteia todo acesso
 *    pela MMU e não toca em nenhuma variável global.
 */
class ControlUnit {
private:
    bool haltStatus; ///< Flag de parada: true quando um HALT foi processado

    /**
     * @brief Despacha uma operação puramente computacional (ADD/SUB/AND/OR)
     * para a ULA, lendo os operandos do RegisterBank e gravando o resultado
     * no registrador de destino.
     */
    void dispararULA(RegisterBank& regBank, ULA& ula, uint16_t opcode,
                     uint16_t regDest, uint16_t regF1, uint16_t regF2);

public:
    ControlUnit();

    /** Reinicia a Unidade de Controle (limpa a flag de HALT). */
    void reset();

    /** Define explicitamente a flag de HALT (usado na restauração de contexto de PCBs). */
    void setHalted(bool halted);

    /** Retorna true se a UC processou um HALT (job atual finalizado). */
    bool isHalted() const;

    /**
     * @brief Etapa de BUSCA (Fetch) — Modo Legado.
     * Lê a palavra de 16 bits apontada pelo PC via LerMemoria, grava no IR e
     * incrementa o PC.
     */
    uint16_t fetch(RegisterBank& regBank);

    /**
     * @brief Etapa de DECODIFICAÇÃO (Decode).
     * Isola opcode e operandos da instrução via mascaramento de bits.
     */
    InstrucaoDecodificada decode(uint16_t IR) const;

    /**
     * @brief Etapa de EXECUÇÃO (Execute) — Modo Legado.
     * Usa endereçamento relativo + OS_RESERVED_MEM via LerMemoria/EscreverMemoria.
     */
    void execute(const InstrucaoDecodificada& instr, RegisterBank& regBank,
                 ULA& ula);

    /**
     * @brief Executa um ciclo completo de instrução — Modo Legado.
     * Mantido 100% compatível com todas as suítes de testes do baseline.
     */
    void step(RegisterBank& regBank, ULA& ula);

    /**
     * @brief Executa um ciclo completo de instrução via IMemoryBus (Modo Multicore).
     * - PC e endereços em LOAD, STORE, BEQ e JUMP são endereços LÓGICOS
     *   (sem soma de OS_RESERVED_MEM).
     * - Não altera nenhuma variável global (`RAM`, `clockGlobal`, `instExecutadas`).
     * - Erros de proteção, opcode inválido ou registrador fora dos limites
     *   retornam `StepResult::error = true` sem lançar exceção não tratada.
     */
    StepResult step(RegisterBank& regBank, ULA& ula, IMemoryBus& memBus,
                    int pid, uint64_t currentCycle);
};

#endif // CONTROL_UNIT_HPP
