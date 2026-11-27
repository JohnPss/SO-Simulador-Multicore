#include "control_unit.hpp"
#include "../../memory.hpp"
#include <exception>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>

// ----------------------------------------------------------------------------
// Construtor e Controle Básico
// ----------------------------------------------------------------------------
ControlUnit::ControlUnit() : haltStatus(false) {}

void ControlUnit::reset() { haltStatus = false; }

void ControlUnit::setHalted(bool halted) { haltStatus = halted; }

bool ControlUnit::isHalted() const { return haltStatus; }

// ----------------------------------------------------------------------------
// Etapa 1: BUSCA (Fetch) — Modo Legado
// ----------------------------------------------------------------------------
uint16_t ControlUnit::fetch(RegisterBank& regBank) {
    uint16_t pc = regBank.getPC();
    uint16_t IR = LerMemoria(pc);

    regBank.setIR(IR);
    regBank.incrementPC();

    return IR;
}

// ----------------------------------------------------------------------------
// Etapa 2: DECODIFICAÇÃO (Decode)
// ----------------------------------------------------------------------------
InstrucaoDecodificada ControlUnit::decode(uint16_t IR) const {
    InstrucaoDecodificada instr;

    instr.opcode       = (IR >> 12) & 0x000F; // Bits [15:12] -> Código da Operação
    instr.regDest      = (IR >> 8)  & 0x000F; // Bits [11:8]  -> Registrador de Destino (ou Fonte 1)
    instr.regF1        = (IR >> 4)  & 0x000F; // Bits [7:4]   -> Primeiro Registrador Fonte
    instr.regF2        = IR & 0x000F;         // Bits [3:0]   -> Segundo Registrador Fonte
    instr.endereco     = IR & 0x00FF;         // Bits [7:0]   -> Endereço imediato (Tipo I)
    instr.enderecoJump = IR & 0x0FFF;         // Bits [11:0]  -> Endereço absoluto (JUMP)

    return instr;
}

// ----------------------------------------------------------------------------
// Despacho para a ULA (operações puramente computacionais)
// ----------------------------------------------------------------------------
void ControlUnit::dispararULA(RegisterBank& regBank, ULA& ula, uint16_t opcode,
                              uint16_t regDest, uint16_t regF1,
                              uint16_t regF2) {
    uint16_t val1 = regBank.read(regF1);
    uint16_t val2 = regBank.read(regF2);

    if (!ula.executeOpcode(opcode, val1, val2)) {
        throw std::runtime_error(
            "ControlUnit::dispararULA - Opcode invalido ou nao computacional: " +
            std::to_string(opcode));
    }

    regBank.write(regDest, static_cast<uint16_t>(ula.result));
}

// ----------------------------------------------------------------------------
// Etapa 3: EXECUÇÃO (Execute) — Modo Legado
// ----------------------------------------------------------------------------
void ControlUnit::execute(const InstrucaoDecodificada& instr,
                          RegisterBank& regBank, ULA& ula) {
    switch (instr.opcode) {
    case OP_LOAD:
        regBank.write(instr.regDest, LerMemoria(instr.endereco + OS_RESERVED_MEM));
        break;

    case OP_STORE:
        EscreverMemoria(instr.endereco + OS_RESERVED_MEM,
                        regBank.read(instr.regDest));
        break;

    case OP_ADD:
    case OP_SUB:
    case OP_AND:
    case OP_OR:
        dispararULA(regBank, ula, instr.opcode, instr.regDest, instr.regF1,
                    instr.regF2);
        break;

    case OP_BEQ:
        ula.execute(SUB, regBank.read(instr.regDest), regBank.read(instr.regF1));
        if (ula.result == 0) {
            regBank.setPC(instr.endereco + OS_RESERVED_MEM);
        }
        break;

    case OP_JUMP:
        regBank.setPC(instr.enderecoJump + OS_RESERVED_MEM);
        break;

    case OP_HALT:
        haltStatus = true;
        break;

    default:
        throw std::runtime_error(
            "ControlUnit::execute - Opcode Invalido detectado: 0x" +
            std::to_string(instr.opcode));
    }
}

// ----------------------------------------------------------------------------
// Ciclo Completo de Instrução — Modo Legado (100% compatível com o baseline)
// ----------------------------------------------------------------------------
void ControlUnit::step(RegisterBank& regBank, ULA& ula) {
    if (haltStatus) {
        return;
    }

    uint16_t IR = fetch(regBank);
    InstrucaoDecodificada instr = decode(IR);
    execute(instr, regBank, ula);

    instExecutadas++;
}

// ----------------------------------------------------------------------------
// Ciclo Completo de Instrução — Modo Multicore via IMemoryBus (sem estado global)
// ----------------------------------------------------------------------------
StepResult ControlUnit::step(RegisterBank& regBank, ULA& ula,
                             IMemoryBus& memBus, int pid,
                             uint64_t currentCycle) {
    StepResult result;
    if (haltStatus) {
        result.halted = true;
        return result;
    }

    // 1. FETCH: lê instrução no endereço lógico apontado pelo PC
    uint16_t pc = regBank.getPC();
    MemoryAccessResult fetchRes =
        memBus.read(pid, pc, /*isFetch=*/true, currentCycle);

    if (fetchRes.protectionError) {
        result.error = true;
        result.errorMessage = fetchRes.errorMessage.empty()
            ? "Erro de protecao na busca de instrucao (fetch)."
            : fetchRes.errorMessage;
        result.halted = true;
        haltStatus = true;
        return result;
    }

    result.busyCycles      += fetchRes.cycles;
    result.stallCycles     += fetchRes.stallCycles;
    result.pageFaults      += fetchRes.pageFault ? 1u : 0u;
    result.pageHits        += fetchRes.pageFault ? 0u : 1u;
    result.dirtyWriteBacks += fetchRes.dirtyWriteBack ? 1u : 0u;

    uint16_t IR = fetchRes.value;
    regBank.setIR(IR);
    regBank.incrementPC();

    // 2. DECODE
    InstrucaoDecodificada instr = decode(IR);

    // 3. EXECUTE (endereços puramente lógicos, sem + OS_RESERVED_MEM)
    try {
        switch (instr.opcode) {
        case OP_LOAD: {
            MemoryAccessResult loadRes =
                memBus.read(pid, instr.endereco, /*isFetch=*/false, currentCycle);
            if (loadRes.protectionError) {
                result.error = true;
                result.errorMessage = loadRes.errorMessage.empty()
                    ? "Erro de protecao em OP_LOAD."
                    : loadRes.errorMessage;
                result.halted = true;
                haltStatus = true;
                return result;
            }
            result.busyCycles      += loadRes.cycles;
            result.stallCycles     += loadRes.stallCycles;
            result.pageFaults      += loadRes.pageFault ? 1u : 0u;
            result.pageHits        += loadRes.pageFault ? 0u : 1u;
            result.dirtyWriteBacks += loadRes.dirtyWriteBack ? 1u : 0u;
            regBank.write(instr.regDest, loadRes.value);
            break;
        }

        case OP_STORE: {
            uint16_t valueToStore = regBank.read(instr.regDest);
            MemoryAccessResult storeRes =
                memBus.write(pid, instr.endereco, valueToStore, currentCycle);
            if (storeRes.protectionError) {
                result.error = true;
                result.errorMessage = storeRes.errorMessage.empty()
                    ? "Erro de protecao em OP_STORE."
                    : storeRes.errorMessage;
                result.halted = true;
                haltStatus = true;
                return result;
            }
            result.busyCycles      += storeRes.cycles;
            result.stallCycles     += storeRes.stallCycles;
            result.pageFaults      += storeRes.pageFault ? 1u : 0u;
            result.pageHits        += storeRes.pageFault ? 0u : 1u;
            result.dirtyWriteBacks += storeRes.dirtyWriteBack ? 1u : 0u;
            break;
        }

        case OP_ADD:
        case OP_SUB:
        case OP_AND:
        case OP_OR:
            dispararULA(regBank, ula, instr.opcode, instr.regDest, instr.regF1,
                        instr.regF2);
            break;

        case OP_BEQ:
            ula.execute(SUB, regBank.read(instr.regDest), regBank.read(instr.regF1));
            if (ula.result == 0) {
                regBank.setPC(instr.endereco);
            }
            break;

        case OP_JUMP:
            regBank.setPC(instr.enderecoJump);
            break;

        case OP_HALT:
            haltStatus = true;
            result.halted = true;
            break;

        default: {
            std::ostringstream oss;
            oss << "ControlUnit::step - Opcode invalido detectado: 0x"
                << std::hex << std::uppercase << instr.opcode;
            result.error = true;
            result.errorMessage = oss.str();
            result.halted = true;
            haltStatus = true;
            return result;
        }
        }
    } catch (const std::exception& e) {
        result.error = true;
        result.errorMessage = e.what();
        result.halted = true;
        haltStatus = true;
        return result;
    }

    result.executed = true;
    return result;
}
