#include "cpu/cpu.hpp"
#include "defines.hpp"
#include "loader/clock_types.hpp"
#include "loader/parser.hpp"
#include "memory/mmu.hpp"
#include "memory/page_table.hpp"
#include "memory/replacement_policy.hpp"
#include "scheduler/pcb.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int gTestsPassed = 0;

void assertTrue(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FALHA] " << msg << std::endl;
        std::exit(1);
    }
}

template <typename T, typename U>
void assertEq(const T& actual, const U& expected, const std::string& msg) {
    if (!(actual == static_cast<T>(expected))) {
        std::cerr << "[FALHA] " << msg
                  << " | obtido=" << actual
                  << " esperado=" << expected << std::endl;
        std::exit(1);
    }
}

ProcessControlBlock makeDataPcb(int pid, uint16_t numPages, uint32_t blockSize = DEFAULT_BLOCK_SIZE) {
    ProcessControlBlock pcb;
    pcb.pid = pid;
    pcb.name = "proc_" + std::to_string(pid);
    pcb.codeSize = 0;
    pcb.logicalMemSize = static_cast<uint16_t>(numPages * blockSize);
    pcb.swapImage.assign(pcb.logicalMemSize, 0u);
    pcb.pageTable.resize(numPages);
    for (uint16_t b = 0; b < numPages; ++b) {
        for (uint16_t off = 0; off < blockSize; ++off) {
            pcb.swapImage[b * blockSize + off] =
                static_cast<uint16_t>((pid << 12) | (b << 4) | off);
        }
    }
    return pcb;
}

ProcessControlBlock buildPcbFromJobData(int pid, const JobData& job,
                                        uint32_t blockSize = DEFAULT_BLOCK_SIZE) {
    ProcessControlBlock pcb;
    pcb.pid = pid;
    pcb.name = job.nomeArquivo;
    pcb.codeSize = static_cast<uint16_t>(job.instrucoes.size());

    uint32_t maxAddr = static_cast<uint32_t>(job.instrucoes.size());
    for (const auto& kv : job.variaveis) {
        if (static_cast<uint32_t>(kv.first) + 1u > maxAddr) {
            maxAddr = static_cast<uint32_t>(kv.first) + 1u;
        }
        pcb.dataAddresses.push_back(kv.first);
    }
    if (maxAddr == 0u) {
        maxAddr = blockSize;
    }

    const uint32_t numPages = (maxAddr + blockSize - 1u) / blockSize;
    pcb.logicalMemSize = static_cast<uint16_t>(numPages * blockSize);
    pcb.swapImage.assign(pcb.logicalMemSize, 0u);
    pcb.pageTable.resize(numPages);

    for (size_t i = 0; i < job.instrucoes.size(); ++i) {
        pcb.swapImage[i] = job.instrucoes[i];
    }
    for (const auto& kv : job.variaveis) {
        pcb.swapImage[kv.first] = kv.second;
    }
    for (uint32_t p = 0; p < numPages; ++p) {
        pcb.pageTable.getEntry(static_cast<uint16_t>(p)).isCode =
            ((p + 1u) * blockSize <= pcb.codeSize);
    }

    return pcb;
}

struct JobRunSummary {
    uint64_t instructions = 0;
    uint64_t pageFaults = 0;
    uint64_t pageHits = 0;
    uint64_t swapOuts = 0;
    uint64_t dirtyWriteBacks = 0;
    uint16_t regs[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint16_t finalPC = 0;
    bool error = false;
    std::string errorMessage;
};

JobRunSummary runJobOnCpuAndMmu(const JobData& job, MMU& mmu,
                                ProcessControlBlock& pcb, int pid = 1) {
    pcb = buildPcbFromJobData(pid, job, mmu.getBlockSize());
    mmu.registerProcess(&pcb);

    CPU cpu;
    cpu.reset();
    cpu.setPC(0);

    JobRunSummary summary;
    uint64_t cycle = 1;
    while (!cpu.isHalted() && cycle <= 100000u) {
        StepResult step = cpu.step(mmu, pid, cycle);
        if (step.error) {
            summary.error = true;
            summary.errorMessage = step.errorMessage;
            break;
        }
        if (step.executed) {
            summary.instructions++;
        }
        cycle += step.busyCycles + step.stallCycles;
    }

    for (uint16_t r = 0; r < 8; ++r) {
        summary.regs[r] = cpu.getRegisterBank().read(r);
    }
    summary.finalPC = cpu.getRegisterBank().getPC();
    summary.pageFaults = pcb.pageFaults;
    summary.pageHits = pcb.pageHits;
    summary.swapOuts = pcb.swapOuts;
    summary.dirtyWriteBacks = pcb.dirtyWriteBacks;
    return summary;
}

// ============================================================================
// Teste 1: Fatiamento de bits e proteção da área reservada do SO [0..511]
// ============================================================================
void testBitSlicingAndOSArea() {
    MMU mmu(16, ReplacementPolicyType::LRU, 4, 20, 20);
    assertEq(mmu.getOffsetBits(), 4u, "offsetBits padrao");
    assertEq(mmu.getBlockSize(), 16u, "blockSize padrao");
    assertEq(mmu.getOffsetMask(), 0x000Fu, "offsetMask padrao");
    assertEq(mmu.getNumFrames(), 16u, "numFrames configurado");
    assertEq(mmu.getPolicyName(), std::string("LRU"), "nome da politica LRU");

    // 0x005A -> bloco 0x005 (5), offset 0xA (10)
    assertEq(mmu.extractBlock(0x005A), 0x0005u, "extractBlock(0x005A)");
    assertEq(mmu.extractOffset(0x005A), 0x000Au, "extractOffset(0x005A)");

    // 0xABCD -> bloco 0x0ABC, offset 0xD
    assertEq(mmu.extractBlock(0xABCD), 0x0ABCu, "extractBlock(0xABCD)");
    assertEq(mmu.extractOffset(0xABCD), 0x000Du, "extractOffset(0xABCD)");

    // Endereço físico nunca invade [0..511]
    assertEq(mmu.computePhysicalAddress(0, 0), 512u, "frame 0 offset 0 -> 512");
    assertEq(mmu.computePhysicalAddress(0, 15), 527u, "frame 0 offset 15 -> 527");
    assertEq(mmu.computePhysicalAddress(3, 7), 512u + 3u * 16u + 7u, "frame 3 offset 7");

    assertTrue(MMU::isAddressInOSArea(0), "addr 0 esta na area do SO");
    assertTrue(MMU::isAddressInOSArea(511), "addr 511 esta na area do SO");
    assertTrue(!MMU::isAddressInOSArea(512), "addr 512 esta fora da area do SO");

    // Offset configurável: offsetBits = 3 -> blockSize = 8, offsetMask = 0x7
    MMU mmu8(8, ReplacementPolicyType::FIFO, 3, 15, 10);
    assertEq(mmu8.getBlockSize(), 8u, "blockSize com offsetBits=3");
    assertEq(mmu8.getOffsetMask(), 0x0007u, "offsetMask com offsetBits=3");
    assertEq(mmu8.extractBlock(0x001D), 3u, "extractBlock(0x001D, 3 bits)");
    assertEq(mmu8.extractOffset(0x001D), 5u, "extractOffset(0x001D, 3 bits)");
    assertEq(mmu8.computePhysicalAddress(2, 5), 512u + 2u * 8u + 5u, "physAddr com offsetBits=3");

    // Valida rejeição de parâmetros inválidos
    bool threwInvalidFrames = false;
    try {
        MMU badMmu(0, ReplacementPolicyType::FIFO);
    } catch (const std::invalid_argument&) {
        threwInvalidFrames = true;
    }
    assertTrue(threwInvalidFrames, "numFrames=0 deve lancar invalid_argument");

    bool threwTooManyFrames = false;
    try {
        MMU badMmu(MAX_USER_FRAMES + 1u, ReplacementPolicyType::FIFO);
    } catch (const std::invalid_argument&) {
        threwTooManyFrames = true;
    }
    assertTrue(threwTooManyFrames, "numFrames > MAX_USER_FRAMES deve lancar invalid_argument");

    std::cout << "[OK] Teste 1: Fatiamento de bits e area reservada do SO" << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 2: Isolamento entre 2 processos (mesmos endereços lógicos)
// ============================================================================
void testProcessIsolation() {
    MMU mmu(8, ReplacementPolicyType::LRU, 4, 20, 20);
    ProcessControlBlock p1 = makeDataPcb(1, 4);
    ProcessControlBlock p2 = makeDataPcb(2, 4);

    mmu.registerProcess(&p1);
    mmu.registerProcess(&p2);

    // Ambos escrevem no MESMO endereço lógico 0x0015 (bloco 1, offset 5)
    auto w1 = mmu.write(1, 0x0015, 0xCAFE, 1);
    auto w2 = mmu.write(2, 0x0015, 0xBEEF, 2);

    assertTrue(!w1.protectionError && w1.pageFault, "P1 escreve 0x0015 com fault inicial");
    assertTrue(!w2.protectionError && w2.pageFault, "P2 escreve 0x0015 com fault inicial");

    const int f1 = p1.pageTable.getEntry(1).frameId;
    const int f2 = p2.pageTable.getEntry(1).frameId;
    assertTrue(f1 >= 0 && f2 >= 0 && f1 != f2, "P1 e P2 devem mapear frames fisicos distintos");

    // Lê de volta ambos os processos no mesmo endereço lógico
    auto r1 = mmu.read(1, 0x0015, false, 3);
    auto r2 = mmu.read(2, 0x0015, false, 4);

    assertTrue(!r1.pageFault && !r1.protectionError, "P1 hit em 0x0015");
    assertTrue(!r2.pageFault && !r2.protectionError, "P2 hit em 0x0015");
    assertEq(r1.value, 0xCAFEu, "P1 preserva 0xCAFE");
    assertEq(r2.value, 0xBEEFu, "P2 preserva 0xBEEF");

    // Verifica que os endereços físicos na RAM unificada não invadem o SO e possuem valores isolados
    const uint32_t phys1 = mmu.computePhysicalAddress(f1, 5);
    const uint32_t phys2 = mmu.computePhysicalAddress(f2, 5);
    assertTrue(!MMU::isAddressInOSArea(phys1) && !MMU::isAddressInOSArea(phys2),
               "Enderecos fisicos fora da area do SO");
    assertEq(mmu.readPhysicalDirect(phys1), 0xCAFEu, "RAM fisica P1 == 0xCAFE");
    assertEq(mmu.readPhysicalDirect(phys2), 0xBEEFu, "RAM fisica P2 == 0xBEEF");

    std::cout << "[OK] Teste 2: Isolamento de memoria entre processos" << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 3: Proteção .text vs .data no nível de palavra + Baseline Jobs
// ============================================================================
void testTextProtectionAndBaselineCompat() {
    MMU mmu(16, ReplacementPolicyType::LRU, 4, 20, 20);

    // Job compacto no bloco 0: .text em [0x00..0x04] (codeSize = 5), .data em [0x0A..0x0C]
    JobData job1;
    assertTrue(JobParser::carregarArquivo("tests/job1_soma.txt", job1),
               "Carregar tests/job1_soma.txt");

    ProcessControlBlock pcb1 = buildPcbFromJobData(1, job1);
    assertEq(pcb1.codeSize, 5u, "job1 codeSize == 5");
    mmu.registerProcess(&pcb1);

    // Tentativa de escrita em .text (vaddr = 0x00 e vaddr = 0x04 < codeSize) DEVE falhar
    auto badW0 = mmu.write(1, 0x0000, 0x1234, 1);
    auto badW4 = mmu.write(1, 0x0004, 0x5678, 2);
    assertTrue(badW0.protectionError, "Escrita em 0x00 (.text) bloqueada");
    assertTrue(badW4.protectionError, "Escrita em 0x04 (.text) bloqueada");
    assertEq(mmu.getStats().protectionErrors, 2u, "protectionErrors == 2");

    // Escrita em .data NO MESMO BLOCO 0 (vaddr = 0x0C >= codeSize) DEVE funcionar!
    auto okW = mmu.write(1, 0x000C, 0x0042, 3);
    assertTrue(!okW.protectionError, "Escrita em 0x0C (.data no bloco 0) permitida");
    assertEq(mmu.readLogicalDirect(1, 0x000C), 0x0042u, "Valor 0x0042 gravado no bloco 0");

    // Executa os 3 jobs do baseline ponta a ponta na CPU + MMU
    {
        MMU runMmu(16, ReplacementPolicyType::LRU, 4, 20, 20);
        ProcessControlBlock p1;
        auto res1 = runJobOnCpuAndMmu(job1, runMmu, p1, 1);
        assertTrue(!res1.error, "job1_soma sem erro: " + res1.errorMessage);
        assertEq(res1.instructions, 5u, "job1_soma 5 instrucoes");
        assertEq(res1.regs[2], 0x000Cu, "job1_soma R2 == 12");
        assertEq(runMmu.readLogicalDirect(1, 0x000C), 0x000Cu, "job1_soma [0x0C] == 12");
    }

    {
        JobData job2;
        assertTrue(JobParser::carregarArquivo("tests/job2_vetor.txt", job2),
                   "Carregar tests/job2_vetor.txt");
        MMU runMmu(16, ReplacementPolicyType::LRU, 4, 20, 20);
        ProcessControlBlock p2;
        auto res2 = runJobOnCpuAndMmu(job2, runMmu, p2, 2);
        assertTrue(!res2.error, "job2_vetor sem erro: " + res2.errorMessage);
        assertEq(res2.instructions, 6u, "job2_vetor 6 instrucoes");
        assertEq(res2.regs[2], 0x000Cu, "job2_vetor R2 == 12");
        assertEq(res2.regs[3], 0x0000u, "job2_vetor R3 == 0");
    }

    {
        JobData job3;
        assertTrue(JobParser::carregarArquivo("tests/job3_loop.txt", job3),
                   "Carregar tests/job3_loop.txt");
        MMU runMmu(16, ReplacementPolicyType::LRU, 4, 20, 20);
        ProcessControlBlock p3;
        auto res3 = runJobOnCpuAndMmu(job3, runMmu, p3, 3);
        assertTrue(!res3.error, "job3_loop sem erro: " + res3.errorMessage);
        assertEq(res3.instructions, 17u, "job3_loop 17 instrucoes");
        assertEq(res3.regs[3], 0x0000u, "job3_loop R3 == 0");
        assertEq(runMmu.readLogicalDirect(3, 0x000C), 0x0000u, "job3_loop [0x0C] == 0");
    }

    std::cout << "[OK] Teste 3: Protecao .text em nivel de palavra e compatibilidade com os 3 jobs do baseline"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 4: Proteção contra fetch fora de .text, fora de logicalMemSize e PID inválido
// ============================================================================
void testFetchNXAndBoundsProtection() {
    MMU mmu(8, ReplacementPolicyType::LRU, 4, 20, 20);

    ProcessControlBlock pcb = makeDataPcb(10, 2); // logicalMemSize = 32 (0x00..0x1F)
    pcb.codeSize = 6; // .text = [0..5], .data = [6..31]
    mmu.registerProcess(&pcb);

    // Fetch válido em [0..5]
    auto okFetch = mmu.read(10, 0x0005, true, 1);
    assertTrue(!okFetch.protectionError, "Fetch em 0x05 (< codeSize) permitido");

    // Fetch inválido em 0x06 (== codeSize -> área .data)
    auto nxFetch = mmu.read(10, 0x0006, true, 2);
    assertTrue(nxFetch.protectionError, "Fetch em 0x06 (.data) bloqueado (NX)");

    // Leitura de dado em 0x06 (isFetch = false) permitida
    auto okDataRead = mmu.read(10, 0x0006, false, 3);
    assertTrue(!okDataRead.protectionError, "Leitura de dado em 0x06 permitida");

    // Leitura e escrita fora de logicalMemSize (0x20 == 32) bloqueadas
    auto oobRead = mmu.read(10, 0x0020, false, 4);
    auto oobWrite = mmu.write(10, 0x0020, 0x1111, 5);
    assertTrue(oobRead.protectionError, "Leitura >= logicalMemSize bloqueada");
    assertTrue(oobWrite.protectionError, "Escrita >= logicalMemSize bloqueada");

    // PID não registrado
    auto badPidRead = mmu.read(999, 0x0000, false, 6);
    auto badPidWrite = mmu.write(999, 0x0000, 0x2222, 7);
    assertTrue(badPidRead.protectionError, "Leitura de PID nao registrado bloqueada");
    assertTrue(badPidWrite.protectionError, "Escrita de PID nao registrado bloqueada");

    assertEq(mmu.getStats().protectionErrors, 5u, "Total de 5 protectionErrors contabilizados");

    std::cout << "[OK] Teste 4: Protecao NX (fetch fora de .text), limites logicos e PID invalido"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 5: Política FIFO (ordem exata de carga, ignora acessos)
// ============================================================================
void testFIFOPolicy() {
    MMU mmu(3, ReplacementPolicyType::FIFO, 4, 20, 20);
    ProcessControlBlock pcb = makeDataPcb(1, 6);
    mmu.registerProcess(&pcb);

    // Carrega blocos 0, 1, 2 (3 faults)
    assertTrue(mmu.read(1, 0x0000, false, 1).pageFault, "FIFO load bloco 0");
    assertTrue(mmu.read(1, 0x0010, false, 2).pageFault, "FIFO load bloco 1");
    assertTrue(mmu.read(1, 0x0020, false, 3).pageFault, "FIFO load bloco 2");

    // Acessa bloco 0 varias vezes — em FIFO isso NAO renova sua posicao!
    assertTrue(!mmu.read(1, 0x0001, false, 4).pageFault, "FIFO hit bloco 0");
    assertTrue(!mmu.read(1, 0x0002, false, 5).pageFault, "FIFO hit bloco 0 novamente");

    // Carrega bloco 3 -> deve substituir bloco 0 (mais antigo carregado)
    auto r3 = mmu.read(1, 0x0030, false, 6);
    assertTrue(r3.pageFault, "FIFO fault bloco 3");
    assertTrue(!pcb.pageTable.getEntry(0).present, "FIFO deve ter desalojado bloco 0");
    assertTrue(pcb.pageTable.getEntry(1).present, "Bloco 1 permanece");
    assertTrue(pcb.pageTable.getEntry(2).present, "Bloco 2 permanece");
    assertTrue(pcb.pageTable.getEntry(3).present, "Bloco 3 presente");

    // Carrega bloco 4 -> deve substituir bloco 1
    assertTrue(mmu.read(1, 0x0040, false, 7).pageFault, "FIFO fault bloco 4");
    assertTrue(!pcb.pageTable.getEntry(1).present, "FIFO deve ter desalojado bloco 1");
    assertTrue(pcb.pageTable.getEntry(2).present, "Bloco 2 permanece");
    assertTrue(pcb.pageTable.getEntry(3).present, "Bloco 3 permanece");
    assertTrue(pcb.pageTable.getEntry(4).present, "Bloco 4 presente");

    assertEq(mmu.getStats().swapOuts, 2u, "FIFO 2 swap-outs");

    std::cout << "[OK] Teste 5: Politica FIFO (eviccao estritamente por ordem de carga)"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 6: Política LRU (localidade temporal + desempate no mesmo ciclo)
// ============================================================================
void testLRUPolicy() {
    MMU mmu(3, ReplacementPolicyType::LRU, 4, 20, 20);
    ProcessControlBlock pcb = makeDataPcb(1, 6);
    mmu.registerProcess(&pcb);

    // Carrega blocos 0, 1, 2 TODOS NO MESMO CICLO (cycle = 10) para testar desempate determinístico!
    assertTrue(mmu.read(1, 0x0000, false, 10).pageFault, "LRU load bloco 0 (cycle 10)");
    assertTrue(mmu.read(1, 0x0010, false, 10).pageFault, "LRU load bloco 1 (cycle 10)");
    assertTrue(mmu.read(1, 0x0020, false, 10).pageFault, "LRU load bloco 2 (cycle 10)");

    // Acessa bloco 0 no mesmo ciclo 10 -> ordem de recência agora é [1 (LRU), 2, 0 (MRU)]
    assertTrue(!mmu.read(1, 0x0003, false, 10).pageFault, "LRU hit bloco 0 (cycle 10)");

    // Carrega bloco 3 -> deve manter bloco 0 (quente) e substituir bloco 1 (LRU)
    assertTrue(mmu.read(1, 0x0030, false, 11).pageFault, "LRU fault bloco 3");
    assertTrue(pcb.pageTable.getEntry(0).present, "LRU manteve bloco 0 (usado recentemente)");
    assertTrue(!pcb.pageTable.getEntry(1).present, "LRU substituiu bloco 1 (menos recente)");
    assertTrue(pcb.pageTable.getEntry(2).present, "Bloco 2 permanece");
    assertTrue(pcb.pageTable.getEntry(3).present, "Bloco 3 presente");

    // Acessa bloco 2 -> ordem de recência: [0 (LRU), 3, 2 (MRU)]
    assertTrue(!mmu.read(1, 0x0025, false, 12).pageFault, "LRU hit bloco 2");

    // Carrega bloco 4 -> deve substituir bloco 0
    assertTrue(mmu.read(1, 0x0040, false, 13).pageFault, "LRU fault bloco 4");
    assertTrue(!pcb.pageTable.getEntry(0).present, "LRU substituiu bloco 0");
    assertTrue(pcb.pageTable.getEntry(2).present, "Bloco 2 permanece");
    assertTrue(pcb.pageTable.getEntry(3).present, "Bloco 3 permanece");
    assertTrue(pcb.pageTable.getEntry(4).present, "Bloco 4 presente");

    std::cout << "[OK] Teste 6: Politica LRU (localidade temporal e desempate deterministico no mesmo ciclo)"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 7: Política Clock / Segunda Chance (ponteiro circular + bit R)
// ============================================================================
void testClockPolicy() {
    MMU mmu(3, ReplacementPolicyType::CLOCK, 4, 20, 20);
    ProcessControlBlock pcb = makeDataPcb(1, 6);
    mmu.registerProcess(&pcb);

    // Carrega blocos 0, 1, 2 nos frames 0, 1, 2 (todos começam com referenced = true, hand = 0)
    assertTrue(mmu.read(1, 0x0000, false, 1).pageFault, "Clock load bloco 0 -> frame 0");
    assertTrue(mmu.read(1, 0x0010, false, 2).pageFault, "Clock load bloco 1 -> frame 1");
    assertTrue(mmu.read(1, 0x0020, false, 3).pageFault, "Clock load bloco 2 -> frame 2");

    // Carrega bloco 3:
    // hand=0 (R=1->0), hand=1 (R=1->0), hand=2 (R=1->0), hand=0 (R=0 -> vitima = frame 0!), hand=1.
    assertTrue(mmu.read(1, 0x0030, false, 4).pageFault, "Clock fault bloco 3");
    assertTrue(!pcb.pageTable.getEntry(0).present, "Clock 1a eviccao: frame 0 (bloco 0)");
    assertEq(pcb.pageTable.getEntry(3).frameId, 0, "Bloco 3 entrou no frame 0");
    // Os demais frames (1 e 2) tiveram R zerado na primeira volta — verificar consistência na PTE!
    assertTrue(!pcb.pageTable.getEntry(1).referenced, "PTE do bloco 1 teve referenced zerado");
    assertTrue(!pcb.pageTable.getEntry(2).referenced, "PTE do bloco 2 teve referenced zerado");
    assertTrue(pcb.pageTable.getEntry(3).referenced, "PTE do bloco 3 recem-carregado tem R=1");

    // Agora referencia bloco 1 (frame 1 -> R=1). Frame 2 (bloco 2) continua com R=0!
    assertTrue(!mmu.read(1, 0x0012, false, 5).pageFault, "Clock hit bloco 1 (seta R=1)");
    assertTrue(pcb.pageTable.getEntry(1).referenced, "Bloco 1 agora tem R=1");

    // Carrega bloco 4:
    // hand está em 1: frame 1 tem R=1 -> ganha segunda chance (R=0), hand avança para 2!
    // frame 2 tem R=0 -> escolhido como vítima! hand avança para 0.
    assertTrue(mmu.read(1, 0x0040, false, 6).pageFault, "Clock fault bloco 4");
    assertTrue(pcb.pageTable.getEntry(1).present, "Clock deu segunda chance ao bloco 1!");
    assertTrue(!pcb.pageTable.getEntry(1).referenced, "Bloco 1 teve R zerado apos segunda chance");
    assertTrue(!pcb.pageTable.getEntry(2).present, "Clock substituiu bloco 2 (R=0)");
    assertEq(pcb.pageTable.getEntry(4).frameId, 2, "Bloco 4 entrou no frame 2");

    std::cout << "[OK] Teste 7: Politica Clock / Segunda Chance (ponteiro circular e sincronia PTE)"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 8: Dirty Bit + Write-Back (integridade após eviction e recarga)
// ============================================================================
void testDirtyBitAndWriteBack() {
    const uint32_t pfCost = 20;
    const uint32_t wbCost = 25;
    MMU mmu(2, ReplacementPolicyType::FIFO, 4, pfCost, wbCost);
    ProcessControlBlock pcb = makeDataPcb(1, 4);
    mmu.registerProcess(&pcb);

    // 1) Carrega bloco 0 (limpo) e modifica palavra 0x0003 -> dirty = true
    auto w0 = mmu.write(1, 0x0003, 0xDEAD, 1);
    assertTrue(w0.pageFault && !w0.dirtyWriteBack, "Fault inicial sem write-back");
    assertEq(w0.stallCycles, pfCost, "stallCycles == pfCost em quadro livre");
    assertTrue(pcb.pageTable.getEntry(0).dirty, "PTE bloco 0 dirty == true");

    // 2) Carrega bloco 1 (apenas leitura -> clean)
    auto r1 = mmu.read(1, 0x0012, false, 2);
    assertTrue(r1.pageFault && !r1.dirtyWriteBack, "Fault bloco 1 em quadro livre");
    assertEq(r1.stallCycles, pfCost, "stallCycles == pfCost");
    assertTrue(!pcb.pageTable.getEntry(1).dirty, "PTE bloco 1 dirty == false");

    // 3) Carrega bloco 2 -> FIFO expulsa bloco 0 (SUJO!)
    auto r2 = mmu.read(1, 0x0024, false, 3);
    assertTrue(r2.pageFault && r2.dirtyWriteBack, "Eviccao de bloco 0 sujo exige write-back");
    assertEq(r2.stallCycles, pfCost + wbCost, "stallCycles == pfCost + wbCost");
    assertEq(mmu.getStats().dirtyWriteBacks, 1u, "MMUStats dirtyWriteBacks == 1");
    assertEq(pcb.dirtyWriteBacks, 1u, "PCB dirtyWriteBacks == 1");
    assertEq(mmu.getStats().swapOuts, 1u, "MMUStats swapOuts == 1");
    assertEq(pcb.swapOuts, 1u, "PCB swapOuts == 1");
    assertEq(pcb.swapImage[0x0003], 0xDEADu, "Write-back gravou 0xDEAD no swapImage");

    // 4) Carrega bloco 3 -> FIFO expulsa bloco 1 (LIMPO!)
    auto r3 = mmu.read(1, 0x0031, false, 4);
    assertTrue(r3.pageFault && !r3.dirtyWriteBack, "Eviccao de bloco 1 limpo sem write-back");
    assertEq(r3.stallCycles, pfCost, "stallCycles == pfCost para vitima limpa");
    assertEq(mmu.getStats().dirtyWriteBacks, 1u, "dirtyWriteBacks permanece 1");
    assertEq(mmu.getStats().swapOuts, 2u, "swapOuts == 2");

    // 5) Recarrega bloco 0 do swapImage -> valor modificado 0xDEAD deve estar intacto!
    auto r0Again = mmu.read(1, 0x0003, false, 5);
    assertTrue(r0Again.pageFault, "Bloco 0 recarregado do swapImage");
    assertEq(r0Again.value, 0xDEADu, "Dado 0xDEAD preservado apos eviction + reload");

    std::cout << "[OK] Teste 8: Dirty bit, Write-Back, penalidade de stall e integridade apos swap"
              << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 9: Anomalia de Belady (sequência direta + execução real de belady_job.txt)
// ============================================================================
void testBeladyAnomaly() {
    // --- (a) Sequência clássica de Belady: 1, 2, 3, 4, 1, 2, 5, 1, 2, 3, 4, 5 ---
    const std::vector<uint16_t> seq = {1, 2, 3, 4, 1, 2, 5, 1, 2, 3, 4, 5};

    auto runDirectSeq = [&](uint32_t frames, ReplacementPolicyType policy) -> uint64_t {
        MMU mmu(frames, policy, 4, 20, 20);
        ProcessControlBlock pcb = makeDataPcb(1, 8);
        mmu.registerProcess(&pcb);
        uint64_t cycle = 1;
        for (uint16_t block : seq) {
            auto res = mmu.read(1, static_cast<uint16_t>(block << 4), false, cycle++);
            assertTrue(!res.protectionError, "Acesso direto Belady sem erro");
        }
        return mmu.getStats().pageFaults;
    };

    const uint64_t fifo3 = runDirectSeq(3, ReplacementPolicyType::FIFO);
    const uint64_t fifo4 = runDirectSeq(4, ReplacementPolicyType::FIFO);
    const uint64_t lru3  = runDirectSeq(3, ReplacementPolicyType::LRU);
    const uint64_t lru4  = runDirectSeq(4, ReplacementPolicyType::LRU);

    assertEq(fifo3, 9u, "Sequencia classica FIFO 3 frames == 9 faults");
    assertEq(fifo4, 10u, "Sequencia classica FIFO 4 frames == 10 faults");
    assertTrue(fifo4 > fifo3, "Anomalia de Belady direta: FIFO(4) > FIFO(3)");
    assertEq(lru3, 10u, "Sequencia classica LRU 3 frames == 10 faults");
    assertEq(lru4, 8u, "Sequencia classica LRU 4 frames == 8 faults");
    assertTrue(lru4 <= lru3, "Propriedade de pilha (LRU): LRU(4) <= LRU(3)");

    // --- (b) Execução REAL de workloads/belady/belady_job.txt na CPU + MMU ---
    JobData beladyJob;
    assertTrue(JobParser::carregarArquivo("workloads/belady/belady_job.txt", beladyJob),
               "Carregar workloads/belady/belady_job.txt");

    auto runBeladyJob = [&](uint32_t frames, ReplacementPolicyType policy) -> uint64_t {
        MMU mmu(frames, policy, 4, 20, 20);
        ProcessControlBlock pcb;
        auto summary = runJobOnCpuAndMmu(beladyJob, mmu, pcb, 1);
        assertTrue(!summary.error, "belady_job.txt sem erro: " + summary.errorMessage);
        assertEq(summary.regs[5], 0x0006u, "belady_job.txt checksum R5 == 6");
        mmu.releaseProcessFrames(1, true);
        assertEq(mmu.readLogicalDirect(1, 0x0051), 0x0006u,
                 "belady_job.txt checksum [0x51] == 6 apos releaseProcessFrames");
        return summary.pageFaults;
    };

    const uint64_t jobFifo4 = runBeladyJob(4, ReplacementPolicyType::FIFO);
    const uint64_t jobFifo5 = runBeladyJob(5, ReplacementPolicyType::FIFO);
    const uint64_t jobLru4  = runBeladyJob(4, ReplacementPolicyType::LRU);
    const uint64_t jobLru5  = runBeladyJob(5, ReplacementPolicyType::LRU);
    const uint64_t jobClk4  = runBeladyJob(4, ReplacementPolicyType::CLOCK);
    const uint64_t jobClk5  = runBeladyJob(5, ReplacementPolicyType::CLOCK);

    assertEq(jobFifo4, 12u, "belady_job.txt FIFO 4 frames == 12 faults");
    assertEq(jobFifo5, 13u, "belady_job.txt FIFO 5 frames == 13 faults");
    assertTrue(jobFifo5 > jobFifo4, "Anomalia de Belady na CPU+MMU: FIFO(5) > FIFO(4)");
    assertEq(jobLru4, 11u, "belady_job.txt LRU 4 frames == 11 faults");
    assertEq(jobLru5, 9u, "belady_job.txt LRU 5 frames == 9 faults");
    assertTrue(jobLru5 <= jobLru4, "LRU monotonico na CPU+MMU: LRU(5) <= LRU(4)");

    std::cout << "[OK] Teste 9: Anomalia de Belady confirmada! "
              << "Direta FIFO(3->4)=" << fifo3 << "->" << fifo4
              << ", LRU(3->4)=" << lru3 << "->" << lru4
              << " | belady_job.txt FIFO(4->5)=" << jobFifo4 << "->" << jobFifo5
              << ", LRU(4->5)=" << jobLru4 << "->" << jobLru5
              << ", CLOCK(4->5)=" << jobClk4 << "->" << jobClk5 << std::endl;
    gTestsPassed++;
}

// ============================================================================
// Teste 10: releaseProcessFrames + readLogicalDirect (preserva dados sem penalidade)
// ============================================================================
void testReleaseProcessFramesAndReadLogicalDirect() {
    MMU mmu(2, ReplacementPolicyType::LRU, 4, 20, 20);
    ProcessControlBlock p1 = makeDataPcb(1, 2);
    ProcessControlBlock p2 = makeDataPcb(2, 2);
    mmu.registerProcess(&p1);
    mmu.registerProcess(&p2);

    // P1 ocupa os 2 frames e suja ambos
    assertTrue(!mmu.write(1, 0x0004, 0x1111, 1).protectionError, "P1 escreve bloco 0");
    assertTrue(!mmu.write(1, 0x0017, 0x2222, 2).protectionError, "P1 escreve bloco 1");

    // readLogicalDirect antes do release (lendo diretamente da RAM) sem alterar estatísticas
    const uint64_t hitsBefore = mmu.getStats().pageHits;
    const uint64_t faultsBefore = mmu.getStats().pageFaults;
    assertEq(mmu.readLogicalDirect(1, 0x0004), 0x1111u, "readLogicalDirect antes do release (0x04)");
    assertEq(mmu.readLogicalDirect(1, 0x0017), 0x2222u, "readLogicalDirect antes do release (0x17)");
    assertEq(mmu.getStats().pageHits, hitsBefore, "readLogicalDirect nao altera pageHits");
    assertEq(mmu.getStats().pageFaults, faultsBefore, "readLogicalDirect nao altera pageFaults");

    // Encerra P1 e libera frames com writeBackDirty = true
    mmu.releaseProcessFrames(1, true);

    // Flush de encerramento NAO deve somar em swapOuts nem dirtyWriteBacks!
    assertEq(mmu.getStats().swapOuts, 0u, "releaseProcessFrames nao incrementa swapOuts");
    assertEq(mmu.getStats().dirtyWriteBacks, 0u, "releaseProcessFrames nao incrementa dirtyWriteBacks");
    assertEq(p1.swapOuts, 0u, "PCB swapOuts == 0 apos release");
    assertEq(p1.dirtyWriteBacks, 0u, "PCB dirtyWriteBacks == 0 apos release");

    // Todos os quadros físicos agora estão livres e PTEs de P1 invalidadas
    for (const auto& f : mmu.getFrames()) {
        assertTrue(!f.occupied, "Frame liberado apos releaseProcessFrames");
    }
    assertTrue(!p1.pageTable.getEntry(0).present, "P1 PTE 0 invalidada");
    assertTrue(!p1.pageTable.getEntry(1).present, "P1 PTE 1 invalidada");

    // readLogicalDirect continua funcionando via swapImage após o release!
    assertEq(mmu.readLogicalDirect(1, 0x0004), 0x1111u, "readLogicalDirect pos-release (0x04)");
    assertEq(mmu.readLogicalDirect(1, 0x0017), 0x2222u, "readLogicalDirect pos-release (0x17)");

    // P2 reutiliza os quadros liberados sem provocar nenhum swap-out!
    auto p2r0 = mmu.read(2, 0x0000, false, 10);
    auto p2r1 = mmu.read(2, 0x0010, false, 11);
    assertTrue(p2r0.pageFault && !p2r0.dirtyWriteBack, "P2 usa frame livre 0");
    assertTrue(p2r1.pageFault && !p2r1.dirtyWriteBack, "P2 usa frame livre 1");
    assertEq(mmu.getStats().swapOuts, 0u, "Zero swap-outs ao reutilizar frames liberados");

    // P1 continua intacto mesmo após P2 sobrescrever fisicamente os mesmos frames na RAM
    assertEq(mmu.readLogicalDirect(1, 0x0004), 0x1111u, "P1 swapImage intacto apos reuso da RAM");
    assertEq(mmu.readLogicalDirect(1, 0x0017), 0x2222u, "P1 swapImage intacto apos reuso da RAM");

    // Testa reset()
    mmu.reset();
    assertEq(mmu.getStats().pageFaults, 0u, "reset zera estatisticas");
    assertEq(mmu.getStats().totalReads, 0u, "reset zera totalReads");
    for (const auto& f : mmu.getFrames()) {
        assertTrue(!f.occupied, "reset libera todos os frames");
    }

    std::cout << "[OK] Teste 10: releaseProcessFrames, readLogicalDirect e reuso de quadros"
              << std::endl;
    gTestsPassed++;
}

} // namespace

int main() {
    std::cout << "=== Executando Suite de Testes da MMU (Modelo Tanenbaum) ===" << std::endl;

    testBitSlicingAndOSArea();
    testProcessIsolation();
    testTextProtectionAndBaselineCompat();
    testFetchNXAndBoundsProtection();
    testFIFOPolicy();
    testLRUPolicy();
    testClockPolicy();
    testDirtyBitAndWriteBack();
    testBeladyAnomaly();
    testReleaseProcessFramesAndReadLogicalDirect();

    std::cout << "=== TODOS OS " << gTestsPassed
              << " TESTES DA MMU PASSARAM COM SUCESSO! ===" << std::endl;
    return 0;
}
