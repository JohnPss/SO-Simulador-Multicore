#ifndef SCHEDULER_HPP
#define SCHEDULER_HPP

#include "../defines.hpp"
#include "pcb.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Interface Global de Escalonamento SMP (IScheduler)
 * ============================================================================
 * Define o contrato comum para as 4 políticas obrigatórias (FCFS, SJN, RR e
 * Prioridade) nos modos Não Preemptivo e Preemptivo, operando sobre uma fila
 * global única (SMP simétrico) que alimenta os `n` núcleos.
 *
 * Regras contratuais de preempção:
 * - No modo NON_PREEMPTIVE, `shouldPreempt()` retorna SEMPRE `false`.
 * - No modo PREEMPTIVE, nunca ocorre preempção se `hasReady() == false`
 *   (evita troca de contexto inútil quando não há outro processo pronto).
 * - `onTickWaiting(currentCycle)` é chamado uma vez por ciclo global para
 *   atualizar a fila READY (ex.: aging determinístico na política PRIORITY).
 */
class IScheduler {
public:
    virtual ~IScheduler() = default;

    /** Insere um processo em estado READY na fila do escalonador. */
    virtual void enqueue(ProcessControlBlock* pcb) = 0;

    /** Retira e retorna o próximo processo a ser despachado, ou nullptr se vazia. */
    virtual ProcessControlBlock* dequeue() = 0;

    /** Retorna true se houver ao menos um processo aguardando na fila READY. */
    virtual bool hasReady() const = 0;

    /** Retorna a quantidade atual de processos na fila READY. */
    virtual size_t readyCount() const = 0;

    /**
     * @brief Decide se o processo `running` atualmente em um núcleo deve sofrer
     * preempção na fronteira de instrução atual.
     */
    virtual bool shouldPreempt(const ProcessControlBlock* running) const = 0;

    /**
     * @brief Hook chamado pelo Kernel a cada ciclo global para todos os
     * processos atualmente em READY (ex.: aging na política PRIORITY).
     */
    virtual void onTickWaiting(uint64_t currentCycle) = 0;

    /** Retorna o nome legível da política ("FCFS", "SJN", "RR", "PRIORITY"). */
    virtual std::string policyName() const = 0;

    /** Retorna o enum da política implementada. */
    virtual SchedulingPolicy policyType() const = 0;

    /** Retorna o modo de execução (NON_PREEMPTIVE ou PREEMPTIVE). */
    virtual ExecutionMode executionMode() const = 0;

    /** Retorna o quantum configurado (em ciclos RUNNING). */
    virtual uint32_t quantum() const = 0;

    /** Limpa a fila interna e reinicia o escalonador. */
    virtual void reset() = 0;
};

/**
 * @brief Escalonador First-Come, First-Served (FCFS).
 * Não preemptivo: ordem FIFO por chegada/PID até HALT.
 * Preemptivo: respeita quantum Q e re-enfileira no final da fila FIFO.
 */
class FCFSScheduler : public IScheduler {
private:
    ExecutionMode mode_;
    uint32_t quantum_;
    std::deque<ProcessControlBlock*> readyQueue_;

public:
    explicit FCFSScheduler(ExecutionMode mode = ExecutionMode::NON_PREEMPTIVE,
                           uint32_t quantum = DEFAULT_QUANTUM);

    void enqueue(ProcessControlBlock* pcb) override;
    ProcessControlBlock* dequeue() override;
    bool hasReady() const override;
    size_t readyCount() const override;
    bool shouldPreempt(const ProcessControlBlock* running) const override;
    void onTickWaiting(uint64_t currentCycle) override;
    std::string policyName() const override;
    SchedulingPolicy policyType() const override;
    ExecutionMode executionMode() const override;
    uint32_t quantum() const override;
    void reset() override;
};

/**
 * @brief Escalonador Shortest Job Next / SRTN com Quantum (SJN).
 * Não preemptivo: escolhe menor `estimatedBurst` (desempate por menor PID).
 * Preemptivo (SRTN): escolhe menor `remainingBurst`; ao zerar quantum ou se
 * houver processo READY com menor `remainingBurst`, realiza preempção.
 */
class SJNScheduler : public IScheduler {
private:
    ExecutionMode mode_;
    uint32_t quantum_;
    std::vector<ProcessControlBlock*> readyList_;

public:
    explicit SJNScheduler(ExecutionMode mode = ExecutionMode::NON_PREEMPTIVE,
                          uint32_t quantum = DEFAULT_QUANTUM);

    void enqueue(ProcessControlBlock* pcb) override;
    ProcessControlBlock* dequeue() override;
    bool hasReady() const override;
    size_t readyCount() const override;
    bool shouldPreempt(const ProcessControlBlock* running) const override;
    void onTickWaiting(uint64_t currentCycle) override;
    std::string policyName() const override;
    SchedulingPolicy policyType() const override;
    ExecutionMode executionMode() const override;
    uint32_t quantum() const override;
    void reset() override;
};

/**
 * @brief Escalonador Round Robin (RR).
 * Não preemptivo: limite assintótico Q -> infinito (equivalente a FCFS).
 * Preemptivo: fila circular FIFO com preempção ao esgotar `quantumRemaining == 0`.
 */
class RRScheduler : public IScheduler {
private:
    ExecutionMode mode_;
    uint32_t quantum_;
    std::deque<ProcessControlBlock*> readyQueue_;

public:
    explicit RRScheduler(ExecutionMode mode = ExecutionMode::PREEMPTIVE,
                         uint32_t quantum = DEFAULT_QUANTUM);

    void enqueue(ProcessControlBlock* pcb) override;
    ProcessControlBlock* dequeue() override;
    bool hasReady() const override;
    size_t readyCount() const override;
    bool shouldPreempt(const ProcessControlBlock* running) const override;
    void onTickWaiting(uint64_t currentCycle) override;
    std::string policyName() const override;
    SchedulingPolicy policyType() const override;
    ExecutionMode executionMode() const override;
    uint32_t quantum() const override;
    void reset() override;
};

/**
 * @brief Escalonador por Prioridade (com Aging anti-starvation no modo preemptivo).
 * Convenção: `1` = prioridade mais alta, `5` = prioridade mais baixa.
 * Desempate: ordem FIFO de inserção na fila (e menor PID inicialmente).
 * No modo preemptivo com `agingEnabled`: a cada `agingInterval` ciclos em READY,
 * decrementa `effectivePriority` até `MIN_PRIORITY (1)` e reseta ao despachar.
 */
class PriorityScheduler : public IScheduler {
private:
    ExecutionMode mode_;
    uint32_t quantum_;
    bool agingEnabled_;
    uint32_t agingInterval_;
    std::vector<ProcessControlBlock*> readyList_;

public:
    explicit PriorityScheduler(ExecutionMode mode = ExecutionMode::NON_PREEMPTIVE,
                               uint32_t quantum = DEFAULT_QUANTUM,
                               bool agingEnabled = true,
                               uint32_t agingInterval = DEFAULT_AGING_INTERVAL);

    void enqueue(ProcessControlBlock* pcb) override;
    ProcessControlBlock* dequeue() override;
    bool hasReady() const override;
    size_t readyCount() const override;
    bool shouldPreempt(const ProcessControlBlock* running) const override;
    void onTickWaiting(uint64_t currentCycle) override;
    std::string policyName() const override;
    SchedulingPolicy policyType() const override;
    ExecutionMode executionMode() const override;
    uint32_t quantum() const override;
    void reset() override;
};

/**
 * @brief Factory que cria a instância concreta de IScheduler conforme configuração.
 */
std::unique_ptr<IScheduler> createScheduler(
    SchedulingPolicy policy,
    ExecutionMode mode,
    uint32_t quantum = DEFAULT_QUANTUM,
    bool agingEnabled = true,
    uint32_t agingInterval = DEFAULT_AGING_INTERVAL);

#endif // SCHEDULER_HPP
