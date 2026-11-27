/**
 * ============================================================================
 * @file test_scheduler.cpp
 * @brief Suíte de Testes Unitários dos Escalonadores SMP (IScheduler)
 * ============================================================================
 * Valida rigorosamente as 4 políticas de escalonamento (FCFS, SJN/SRTN, RR,
 * PRIORITY + Aging) nos 2 modos de execução (NON_PREEMPTIVE e PREEMPTIVE),
 * bem como a factory `createScheduler` e invariantes de fila vazia/preempção.
 */

#include "defines.hpp"
#include "scheduler/pcb.hpp"
#include "scheduler/scheduler.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_testsPassed = 0;

void failCheck(const char* expr, const char* file, int line, const std::string& msg) {
    std::cerr << "[FALHA] " << file << ":" << line << " -> (" << expr << ")";
    if (!msg.empty()) {
        std::cerr << " | " << msg;
    }
    std::cerr << "\n";
    std::exit(1);
}

#define CHECK(expr)                                                     \
    do {                                                                \
        if (!(expr)) {                                                  \
            failCheck(#expr, __FILE__, __LINE__, "");                   \
        }                                                               \
    } while (false)

#define CHECK_MSG(expr, msg)                                            \
    do {                                                                \
        if (!(expr)) {                                                  \
            failCheck(#expr, __FILE__, __LINE__, (msg));                \
        }                                                               \
    } while (false)

ProcessControlBlock makePcb(int pid,
                            int priority = DEFAULT_PRIORITY,
                            uint32_t estimatedBurst = 10,
                            uint32_t remainingBurst = 0,
                            uint32_t quantumRemaining = DEFAULT_QUANTUM) {
    ProcessControlBlock pcb;
    pcb.pid               = pid;
    pcb.name              = "job_" + std::to_string(pid);
    pcb.priority          = priority;
    pcb.effectivePriority = priority;
    pcb.estimatedBurst    = estimatedBurst;
    pcb.remainingBurst    = (remainingBurst == 0) ? estimatedBurst : remainingBurst;
    pcb.waitingSinceAging = 0;
    pcb.state             = ProcessState::READY;
    pcb.quantumRemaining  = quantumRemaining;
    return pcb;
}

// ============================================================================
// 1. Factory, Metadados e Comportamento em Fila Vazia
// ============================================================================
void testFactoryAndEmptyBehavior() {
    const std::vector<SchedulingPolicy> policies = {
        SchedulingPolicy::FCFS,
        SchedulingPolicy::SJN,
        SchedulingPolicy::RR,
        SchedulingPolicy::PRIORITY
    };
    const std::vector<ExecutionMode> modes = {
        ExecutionMode::NON_PREEMPTIVE,
        ExecutionMode::PREEMPTIVE
    };

    ProcessControlBlock running = makePcb(99, 3, 20, 20, 0);
    running.state = ProcessState::RUNNING;

    for (SchedulingPolicy policy : policies) {
        for (ExecutionMode mode : modes) {
            auto sched = createScheduler(policy, mode, 12, true, 25);
            CHECK(sched != nullptr);
            CHECK(sched->policyType() == policy);
            CHECK(sched->policyName() == std::string(schedulingPolicyToString(policy)));
            CHECK(sched->executionMode() == mode);
            CHECK(sched->quantum() == 12u);

            // Fila vazia
            CHECK(!sched->hasReady());
            CHECK(sched->readyCount() == 0u);
            CHECK(sched->dequeue() == nullptr);

            // Nunca preempta quando running == nullptr ou quando a fila READY está vazia
            CHECK(!sched->shouldPreempt(nullptr));
            CHECK(!sched->shouldPreempt(&running));

            // reset() deve limpar a fila
            ProcessControlBlock p1 = makePcb(1, 2, 15);
            sched->enqueue(&p1);
            CHECK(sched->hasReady());
            CHECK(sched->readyCount() == 1u);
            sched->reset();
            CHECK(!sched->hasReady());
            CHECK(sched->readyCount() == 0u);
            CHECK(sched->dequeue() == nullptr);
        }
    }

    ++g_testsPassed;
    std::cout << "[OK] testFactoryAndEmptyBehavior\n";
}

// ============================================================================
// 2. FCFS — Não Preemptivo e Preemptivo
// ============================================================================
void testFCFSNonPreemptive() {
    FCFSScheduler sched(ExecutionMode::NON_PREEMPTIVE, 10);
    CHECK(sched.policyType() == SchedulingPolicy::FCFS);
    CHECK(sched.policyName() == "FCFS");
    CHECK(sched.executionMode() == ExecutionMode::NON_PREEMPTIVE);

    // Inserção fora de ordem de PID: FCFS deve respeitar estritamente a ordem FIFO de chegada
    ProcessControlBlock p10 = makePcb(10, 5, 100);
    ProcessControlBlock p2  = makePcb(2,  1, 5);
    ProcessControlBlock p7  = makePcb(7,  3, 20);

    sched.enqueue(&p10);
    sched.enqueue(&p2);
    sched.enqueue(&p7);
    CHECK(sched.readyCount() == 3u);

    ProcessControlBlock running = makePcb(1, 5, 50, 50, 0);
    running.state = ProcessState::RUNNING;

    // Em NON_PREEMPTIVE, nunca preempta mesmo com quantumRemaining == 0 e fila cheia
    CHECK_MSG(!sched.shouldPreempt(&running),
              "FCFS NON_PREEMPTIVE nao deve preemptar mesmo com quantum 0");

    CHECK(sched.dequeue() == &p10);
    CHECK(sched.dequeue() == &p2);
    CHECK(sched.dequeue() == &p7);
    CHECK(sched.dequeue() == nullptr);

    ++g_testsPassed;
    std::cout << "[OK] testFCFSNonPreemptive\n";
}

void testFCFSPreemptive() {
    FCFSScheduler sched(ExecutionMode::PREEMPTIVE, 8);
    CHECK(sched.executionMode() == ExecutionMode::PREEMPTIVE);
    CHECK(sched.quantum() == 8u);

    ProcessControlBlock p1 = makePcb(1, 3, 20, 20, 8);
    ProcessControlBlock p2 = makePcb(2, 3, 20, 20, 8);
    ProcessControlBlock p3 = makePcb(3, 3, 20, 20, 8);

    sched.enqueue(&p1);
    sched.enqueue(&p2);
    sched.enqueue(&p3);

    // Despacha P1
    ProcessControlBlock* running = sched.dequeue();
    CHECK(running == &p1);
    running->state = ProcessState::RUNNING;

    // Quantum restante > 0 -> não preempta
    running->quantumRemaining = 3;
    CHECK(!sched.shouldPreempt(running));

    // Quantum esgotado e há processos prontos -> preempta
    running->quantumRemaining = 0;
    CHECK_MSG(sched.shouldPreempt(running),
              "FCFS PREEMPTIVE deve preemptar quando quantumRemaining == 0 e ha READY");

    // Re-enfileira P1 ao final da fila FIFO
    running->state = ProcessState::READY;
    sched.enqueue(running);

    // Próximos na ordem FIFO: P2, P3, P1
    CHECK(sched.dequeue() == &p2);
    CHECK(sched.dequeue() == &p3);
    ProcessControlBlock* last = sched.dequeue();
    CHECK(last == &p1);
    CHECK(!sched.hasReady());

    // Fila vazia: não preempta mesmo com quantum == 0
    last->state = ProcessState::RUNNING;
    last->quantumRemaining = 0;
    CHECK_MSG(!sched.shouldPreempt(last),
              "FCFS PREEMPTIVE nao deve preemptar quando a fila READY esta vazia");

    ++g_testsPassed;
    std::cout << "[OK] testFCFSPreemptive\n";
}

// ============================================================================
// 3. SJN (Não Preemptivo) e SRTN (Preemptivo)
// ============================================================================
void testSJNNonPreemptive() {
    SJNScheduler sched(ExecutionMode::NON_PREEMPTIVE, 10);
    CHECK(sched.policyType() == SchedulingPolicy::SJN);
    CHECK(sched.policyName() == "SJN");

    // Testa menor estimatedBurst e desempate por menor PID (mesmo se PID maior entrar antes)
    ProcessControlBlock p1 = makePcb(1, 3, 50);
    ProcessControlBlock p5 = makePcb(5, 3, 10);
    ProcessControlBlock p3 = makePcb(3, 3, 30);
    ProcessControlBlock p2 = makePcb(2, 3, 10);
    ProcessControlBlock p4 = makePcb(4, 3, 30);

    sched.enqueue(&p1);
    sched.enqueue(&p5); // est=10, pid=5 (inserido antes de pid=2)
    sched.enqueue(&p3); // est=30, pid=3
    sched.enqueue(&p2); // est=10, pid=2 (deve vencer p5 no desempate por menor PID)
    sched.enqueue(&p4); // est=30, pid=4

    // Em NON_PREEMPTIVE, nunca preempta mesmo se houver processo muito menor pronto
    ProcessControlBlock running = makePcb(9, 3, 200, 200, 0);
    running.state = ProcessState::RUNNING;
    CHECK_MSG(!sched.shouldPreempt(&running),
              "SJN NON_PREEMPTIVE nao deve preemptar");

    CHECK(sched.dequeue() == &p2); // est=10, pid=2
    CHECK(sched.dequeue() == &p5); // est=10, pid=5
    CHECK(sched.dequeue() == &p3); // est=30, pid=3
    CHECK(sched.dequeue() == &p4); // est=30, pid=4
    CHECK(sched.dequeue() == &p1); // est=50, pid=1
    CHECK(sched.dequeue() == nullptr);

    ++g_testsPassed;
    std::cout << "[OK] testSJNNonPreemptive\n";
}

void testSJNPreemptiveSRTN() {
    SJNScheduler sched(ExecutionMode::PREEMPTIVE, 10);
    CHECK(sched.executionMode() == ExecutionMode::PREEMPTIVE);

    // Em modo preemptivo (SRTN), a seleção usa remainingBurst (e não estimatedBurst),
    // com desempate por menor PID.
    ProcessControlBlock p1 = makePcb(1, 3, 100, 12, 10); // est=100, rem=12
    ProcessControlBlock p2 = makePcb(2, 3, 20,  20, 10); // est=20,  rem=20
    ProcessControlBlock p3 = makePcb(3, 3, 80,  5,  10); // est=80,  rem=5  (menor rem!)
    ProcessControlBlock p4 = makePcb(4, 3, 30,  12, 10); // est=30,  rem=12 (empate com p1 -> p1 vence)

    sched.enqueue(&p4);
    sched.enqueue(&p2);
    sched.enqueue(&p1);
    sched.enqueue(&p3);

    // Running tem remainingBurst maior (25) que p3 (5) -> deve preemptar mesmo com quantum > 0
    ProcessControlBlock runningLong = makePcb(10, 3, 40, 25, 6);
    runningLong.state = ProcessState::RUNNING;
    CHECK_MSG(sched.shouldPreempt(&runningLong),
              "SRTN deve preemptar quando ha processo READY com menor remainingBurst");

    // Running tem remainingBurst menor (2) que todos na fila (min = 5) e quantum > 0 -> não preempta
    ProcessControlBlock runningShort = makePcb(11, 3, 10, 2, 6);
    runningShort.state = ProcessState::RUNNING;
    CHECK_MSG(!sched.shouldPreempt(&runningShort),
              "SRTN nao deve preemptar quando running tem o menor remainingBurst e quantum > 0");

    // Ordem de despacho: p3 (rem=5), p1 (rem=12, pid=1), p4 (rem=12, pid=4), p2 (rem=20)
    CHECK(sched.dequeue() == &p3);
    CHECK(sched.dequeue() == &p1);
    CHECK(sched.dequeue() == &p4);
    CHECK(sched.dequeue() == &p2);
    CHECK(!sched.hasReady());

    // Sem processos prontos, nunca preempta
    runningLong.quantumRemaining = 0;
    CHECK(!sched.shouldPreempt(&runningLong));

    ++g_testsPassed;
    std::cout << "[OK] testSJNPreemptiveSRTN\n";
}

// ============================================================================
// 4. Round Robin (RR) — Preemptivo e Não Preemptivo
// ============================================================================
void testRRPreemptiveCircularRotation() {
    RRScheduler sched(ExecutionMode::PREEMPTIVE, 5);
    CHECK(sched.policyType() == SchedulingPolicy::RR);
    CHECK(sched.policyName() == "RR");
    CHECK(sched.executionMode() == ExecutionMode::PREEMPTIVE);
    CHECK(sched.quantum() == 5u);

    ProcessControlBlock p1 = makePcb(1, 3, 30);
    ProcessControlBlock p2 = makePcb(2, 3, 30);
    ProcessControlBlock p3 = makePcb(3, 3, 30);

    sched.enqueue(&p1);
    sched.enqueue(&p2);
    sched.enqueue(&p3);

    // Simula 3 rodadas completas de rotação circular justa (9 despachos)
    const std::vector<ProcessControlBlock*> expectedOrder = {
        &p1, &p2, &p3,
        &p1, &p2, &p3,
        &p1, &p2, &p3
    };

    for (ProcessControlBlock* expected : expectedOrder) {
        ProcessControlBlock* running = sched.dequeue();
        CHECK(running == expected);
        running->state = ProcessState::RUNNING;

        // Durante a fatia de quantum (5 -> 1), não deve preemptar
        for (uint32_t q = 5; q >= 1; --q) {
            running->quantumRemaining = q;
            CHECK(!sched.shouldPreempt(running));
        }

        // Ao zerar quantum com outros processos na fila, deve preemptar
        running->quantumRemaining = 0;
        CHECK_MSG(sched.shouldPreempt(running),
                  "RR PREEMPTIVE deve preemptar quando quantumRemaining == 0 e ha READY");

        running->state = ProcessState::READY;
        sched.enqueue(running);
    }

    // Esvazia fila até restar apenas 1 processo em execução: sem preempção com fila vazia
    ProcessControlBlock* a = sched.dequeue();
    ProcessControlBlock* b = sched.dequeue();
    ProcessControlBlock* c = sched.dequeue();
    CHECK(a != nullptr && b != nullptr && c != nullptr);
    CHECK(!sched.hasReady());

    c->state = ProcessState::RUNNING;
    c->quantumRemaining = 0;
    CHECK(!sched.shouldPreempt(c));

    ++g_testsPassed;
    std::cout << "[OK] testRRPreemptiveCircularRotation\n";
}

void testRRNonPreemptive() {
    RRScheduler sched(ExecutionMode::NON_PREEMPTIVE, 5);
    CHECK(sched.executionMode() == ExecutionMode::NON_PREEMPTIVE);

    ProcessControlBlock p1 = makePcb(1);
    ProcessControlBlock p2 = makePcb(2);
    sched.enqueue(&p1);
    sched.enqueue(&p2);

    ProcessControlBlock* running = sched.dequeue();
    CHECK(running == &p1);
    running->state = ProcessState::RUNNING;
    running->quantumRemaining = 0;

    CHECK_MSG(!sched.shouldPreempt(running),
              "RR NON_PREEMPTIVE nao deve preemptar");
    CHECK(sched.dequeue() == &p2);

    ++g_testsPassed;
    std::cout << "[OK] testRRNonPreemptive\n";
}

// ============================================================================
// 5. Prioridade — Seleção, Desempate FIFO, Aging e Rodízio de Mesma Prioridade
// ============================================================================
void testPrioritySelectionAndFifoTieBreak() {
    PriorityScheduler sched(ExecutionMode::NON_PREEMPTIVE, 10, true, 15);
    CHECK(sched.policyType() == SchedulingPolicy::PRIORITY);
    CHECK(sched.policyName() == "PRIORITY");

    // 1 = prioridade mais alta, 5 = mais baixa; desempate por ordem FIFO de inserção
    ProcessControlBlock p1  = makePcb(1,  3, 20);
    ProcessControlBlock p10 = makePcb(10, 1, 20); // prio 1, entra antes de pid 2
    ProcessControlBlock p2  = makePcb(2,  1, 20); // prio 1, entra depois de pid 10
    ProcessControlBlock p3  = makePcb(3,  5, 20);
    ProcessControlBlock p4  = makePcb(4,  3, 20); // prio 3, entra depois de pid 1

    sched.enqueue(&p1);
    sched.enqueue(&p10);
    sched.enqueue(&p2);
    sched.enqueue(&p3);
    sched.enqueue(&p4);

    // Em NON_PREEMPTIVE, não preempta mesmo havendo processo de prioridade 1 na fila
    ProcessControlBlock runningLow = makePcb(99, 5, 30, 30, 0);
    runningLow.state = ProcessState::RUNNING;
    CHECK(!sched.shouldPreempt(&runningLow));

    CHECK(sched.dequeue() == &p10); // prio 1 (1º inserido)
    CHECK(sched.dequeue() == &p2);  // prio 1 (2º inserido)
    CHECK(sched.dequeue() == &p1);  // prio 3 (1º inserido)
    CHECK(sched.dequeue() == &p4);  // prio 3 (2º inserido)
    CHECK(sched.dequeue() == &p3);  // prio 5
    CHECK(sched.dequeue() == nullptr);

    ++g_testsPassed;
    std::cout << "[OK] testPrioritySelectionAndFifoTieBreak\n";
}

void testPriorityPreemptiveAgingEnabled() {
    constexpr uint32_t kQuantum       = 10;
    constexpr uint32_t kAgingInterval = 5;

    PriorityScheduler sched(ExecutionMode::PREEMPTIVE, kQuantum,
                            /*agingEnabled=*/true, kAgingInterval);

    ProcessControlBlock running  = makePcb(1, 2, 100, 100, 8); // prio 2 rodando
    running.state = ProcessState::RUNNING;

    ProcessControlBlock starving = makePcb(2, 5, 20, 20, kQuantum); // prio 5 esperando
    sched.enqueue(&starving);

    // Antes do aging: starving tem prio 5 > running (2) -> não preempta
    CHECK(starving.effectivePriority == 5);
    CHECK(!sched.shouldPreempt(&running));

    // Avança 5 ticks -> effectivePriority: 5 -> 4
    for (uint64_t t = 1; t <= 5; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK_MSG(starving.effectivePriority == 4, "Apos 1 agingInterval, prio 5 deve virar 4");
    CHECK(!sched.shouldPreempt(&running));

    // Avança mais 5 ticks (total 10) -> effectivePriority: 4 -> 3
    for (uint64_t t = 6; t <= 10; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK(starving.effectivePriority == 3);
    CHECK(!sched.shouldPreempt(&running));

    // Avança mais 5 ticks (total 15) -> effectivePriority: 3 -> 2 (empate com running, quantum > 0)
    for (uint64_t t = 11; t <= 15; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK(starving.effectivePriority == 2);
    CHECK(!sched.shouldPreempt(&running));

    // Avança mais 5 ticks (total 20) -> effectivePriority: 2 -> 1 (MIN_PRIORITY)
    for (uint64_t t = 16; t <= 20; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK_MSG(starving.effectivePriority == MIN_PRIORITY,
              "Apos 4 intervalos de aging, prio 5 deve atingir MIN_PRIORITY (1)");

    // Agora starving (effectivePriority == 1) DEVE preemptar running (effectivePriority == 2)
    // mesmo com running.quantumRemaining > 0!
    CHECK_MSG(sched.shouldPreempt(&running),
              "Processo faminto promovido a prio 1 deve preemptar processo de prio 2");

    // Mais ticks não podem reduzir abaixo de MIN_PRIORITY (1)
    for (uint64_t t = 21; t <= 35; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK(starving.effectivePriority == MIN_PRIORITY);

    // Ao competir com outro processo de prioridade base 2, o faminto promovido vence no dequeue.
    // A prioridade efetiva promovida é mantida durante o quantum atribuído (evitando
    // re-preempção imediata de 0 instruções) e resetada pelo Core na preempção/fim do quantum.
    ProcessControlBlock normalPrio2 = makePcb(3, 2, 20, 20, kQuantum);
    sched.enqueue(&normalPrio2);
    ProcessControlBlock* chosen = sched.dequeue();
    CHECK(chosen == &starving);
    CHECK(chosen->effectivePriority == MIN_PRIORITY);

    ++g_testsPassed;
    std::cout << "[OK] testPriorityPreemptiveAgingEnabled\n";
}

void testPriorityPreemptiveAgingDisabled() {
    constexpr uint32_t kQuantum       = 10;
    constexpr uint32_t kAgingInterval = 5;

    PriorityScheduler sched(ExecutionMode::PREEMPTIVE, kQuantum,
                            /*agingEnabled=*/false, kAgingInterval);

    ProcessControlBlock running  = makePcb(1, 2, 100, 100, 8);
    running.state = ProcessState::RUNNING;

    ProcessControlBlock starving = makePcb(2, 5, 20, 20, kQuantum);
    sched.enqueue(&starving);

    // Mesmo após 50 ticks (10x o agingInterval), effectivePriority NÃO muda
    for (uint64_t t = 1; t <= 50; ++t) {
        sched.onTickWaiting(t);
    }
    CHECK_MSG(starving.effectivePriority == 5,
              "Com agingEnabled=false, effectivePriority nao deve mudar");
    CHECK_MSG(!sched.shouldPreempt(&running),
              "Sem aging, processo prio 5 nao deve preemptar processo prio 2");

    // Um processo de prioridade 2 inserido depois ainda vence o de prioridade 5
    ProcessControlBlock normalPrio2 = makePcb(3, 2, 20, 20, kQuantum);
    sched.enqueue(&normalPrio2);
    CHECK(sched.dequeue() == &normalPrio2);
    CHECK(sched.dequeue() == &starving);

    ++g_testsPassed;
    std::cout << "[OK] testPriorityPreemptiveAgingDisabled\n";
}

void testPriorityQuantumRotationSamePriority() {
    PriorityScheduler sched(ExecutionMode::PREEMPTIVE, 6,
                            /*agingEnabled=*/false, 30);

    ProcessControlBlock p1 = makePcb(1, 2, 40, 40, 6);
    ProcessControlBlock p2 = makePcb(2, 2, 40, 40, 6);
    ProcessControlBlock p3 = makePcb(3, 4, 40, 40, 6);

    sched.enqueue(&p1);
    sched.enqueue(&p2);
    sched.enqueue(&p3);

    // Despacha P1 (prio 2)
    ProcessControlBlock* r1 = sched.dequeue();
    CHECK(r1 == &p1);
    r1->state = ProcessState::RUNNING;

    // Com quantum > 0 e P2 na mesma prioridade (2), não preempta
    r1->quantumRemaining = 2;
    CHECK(!sched.shouldPreempt(r1));

    // Ao zerar quantum e haver P2 com a mesma effectivePriority (2), deve preemptar (rodízio!)
    r1->quantumRemaining = 0;
    CHECK_MSG(sched.shouldPreempt(r1),
              "PRIORITY PREEMPTIVE deve fazer rodizio por quantum entre processos de mesma prioridade");

    // Re-enfileira P1 -> próximo despachado deve ser P2 (FIFO entre prio 2), não P1 nem P3
    r1->state = ProcessState::READY;
    sched.enqueue(r1);
    ProcessControlBlock* r2 = sched.dequeue();
    CHECK(r2 == &p2);
    r2->state = ProcessState::RUNNING;
    r2->quantumRemaining = 0;
    CHECK(sched.shouldPreempt(r2));

    r2->state = ProcessState::READY;
    sched.enqueue(r2);
    CHECK(sched.dequeue() == &p1);
    CHECK(sched.dequeue() == &p2);
    CHECK(sched.dequeue() == &p3);

    ++g_testsPassed;
    std::cout << "[OK] testPriorityQuantumRotationSamePriority\n";
}

} // namespace

int main() {
    std::cout << "=== Iniciando Suite de Testes: test_scheduler ===\n";

    testFactoryAndEmptyBehavior();
    testFCFSNonPreemptive();
    testFCFSPreemptive();
    testSJNNonPreemptive();
    testSJNPreemptiveSRTN();
    testRRPreemptiveCircularRotation();
    testRRNonPreemptive();
    testPrioritySelectionAndFifoTieBreak();
    testPriorityPreemptiveAgingEnabled();
    testPriorityPreemptiveAgingDisabled();
    testPriorityQuantumRotationSamePriority();

    std::cout << "=== Todos os " << g_testsPassed
              << " testes de test_scheduler passaram com sucesso! ===\n";
    return 0;
}
