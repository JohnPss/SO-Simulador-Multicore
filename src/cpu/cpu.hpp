#ifndef CPU_HPP
#define CPU_HPP

#include "../defines.hpp"
#include "../memory.hpp"
#include "../memory/memory_bus.hpp"
#include "control/control_unit.hpp"
#include "registers/register_bank.hpp"
#include "ula/ula.hpp"
#include <cstdint>
#include <iostream>
#include <ostream>

/**
 * ============================================================================
 * @brief Unidade Central de Processamento (CPU)
 * ============================================================================
 * Atua como o núcleo integrador da arquitetura computacional simulada.
 *
 * Responsabilidades:
 * 1. Integração Modular: possui o Banco de Registradores (RegisterBank),
 *    a ULA e a Unidade de Controle (ControlUnit).
 * 2. Delegação do Ciclo de Instrução: aciona `controlUnit.step(...)`.
 * 3. Suporte Dual (Legado + Multicore):
 *    - `step()` mantém 100% de compatibilidade com o baseline single-core.
 *    - `step(IMemoryBus&, pid, currentCycle)` opera com endereçamento lógico
 *      via MMU, totalmente livre de estado global.
 */
class CPU {
private:
    RegisterBank regBank;     ///< Banco de Registradores modularizado (R0..R7, PC, IR)
    ULA ula;                  ///< Unidade Lógica e Aritmética modularizada
    ControlUnit controlUnit;  ///< Unidade de Controle: orquestra Fetch -> Decode -> Execute

public:
    CPU();

    /** Reinicia a CPU (zera registradores, aponta PC para OS_RESERVED_MEM e limpa HALT). */
    void reset();

    /** Define o valor do Program Counter. */
    void setPC(uint16_t startAddress);

    /** Define explicitamente a flag de HALT (usado ao restaurar contexto de um PCB). */
    void setHalted(bool halted);

    /** Retorna true se a UC já processou um HALT (job atual finalizado). */
    bool isHalted() const;

    /**
     * @brief Executa um ciclo completo de instrução — Modo Legado (baseline).
     * @throws std::runtime_error se a UC encontrar um opcode desconhecido.
     */
    void step();

    /**
     * @brief Executa um ciclo completo de instrução — Modo Multicore (IMemoryBus).
     * @param memBus       Interface de memória (MMU ou mock de teste).
     * @param pid          Identificador do processo em execução neste núcleo.
     * @param currentCycle Ciclo global atual da simulação.
     * @return Estrutura StepResult com custos de ciclos, stalls e status.
     */
    StepResult step(IMemoryBus& memBus, int pid, uint64_t currentCycle);

    /** Exibe o estado atual da CPU (PC, IR e registradores) em qualquer stream. */
    void imprimirEstado(std::ostream& out = std::cout) const;

    /** Acesso ao Banco de Registradores. */
    RegisterBank& getRegisterBank();
    const RegisterBank& getRegisterBank() const;

    /** Acesso à ULA. */
    ULA& getULA();
    const ULA& getULA() const;

    /** Acesso à Unidade de Controle. */
    ControlUnit& getControlUnit();
    const ControlUnit& getControlUnit() const;
};

#endif // CPU_HPP
