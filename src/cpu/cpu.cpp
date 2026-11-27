#include "cpu.hpp"
#include <iostream>

// ----------------------------------------------------------------------------
// Construtor e Controle Básico da CPU
// ----------------------------------------------------------------------------
CPU::CPU() {
    reset();
}

void CPU::reset() {
    regBank.reset();
    regBank.setPC(OS_RESERVED_MEM); // Inicia apontando para a área do job no modo legado
    controlUnit.reset();            // Limpa a flag de HALT da UC
}

void CPU::setPC(uint16_t startAddress) {
    regBank.setPC(startAddress);
}

void CPU::setHalted(bool halted) {
    controlUnit.setHalted(halted);
}

bool CPU::isHalted() const {
    return controlUnit.isHalted();
}

RegisterBank& CPU::getRegisterBank() {
    return regBank;
}

const RegisterBank& CPU::getRegisterBank() const {
    return regBank;
}

ULA& CPU::getULA() {
    return ula;
}

const ULA& CPU::getULA() const {
    return ula;
}

ControlUnit& CPU::getControlUnit() {
    return controlUnit;
}

const ControlUnit& CPU::getControlUnit() const {
    return controlUnit;
}

// ----------------------------------------------------------------------------
// Ciclo de Instrução (Modo Legado e Modo Multicore via IMemoryBus)
// ----------------------------------------------------------------------------
void CPU::step() {
    controlUnit.step(regBank, ula);
}

StepResult CPU::step(IMemoryBus& memBus, int pid, uint64_t currentCycle) {
    return controlUnit.step(regBank, ula, memBus, pid, currentCycle);
}

// ----------------------------------------------------------------------------
// Impressão do Estado da CPU
// ----------------------------------------------------------------------------
void CPU::imprimirEstado(std::ostream& out) const {
    regBank.imprimirEstado(out);
}
