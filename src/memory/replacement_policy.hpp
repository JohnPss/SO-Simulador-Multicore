#ifndef REPLACEMENT_POLICY_HPP
#define REPLACEMENT_POLICY_HPP

#include "../defines.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

/**
 * ============================================================================
 * @brief Metadados de um Quadro Físico na RAM Compartilhada (FrameInfo)
 * ============================================================================
 * Descreve o estado atual de cada quadro físico `0..M-1` no pool global da MMU.
 */
struct FrameInfo {
    int frameId              = -1;    ///< Índice do quadro físico no pool [0..numFrames-1]
    bool occupied            = false; ///< true se o quadro está alocado a alguma página
    int ownerPid             = -1;    ///< PID do processo proprietário (-1 se livre)
    uint16_t logicalBlock    = 0;     ///< Número do bloco lógico residente neste quadro
    bool dirty               = false; ///< true se sofreu escrita (exige write-back ao sair)
    bool referenced          = false; ///< Bit de referência (usado por Clock/Segunda Chance)
    uint64_t loadedCycle     = 0;     ///< Ciclo global de carga no quadro (FIFO)
    uint64_t lastAccessCycle = 0;     ///< Ciclo global do último acesso (LRU)
};

/**
 * ============================================================================
 * @brief Interface das Políticas de Substituição de Páginas (IReplacementPolicy)
 * ============================================================================
 * Implementada em `src/memory/replacement_policy.cpp` para FIFO, LRU e Clock.
 *
 * Determinismo multicore: quando dois núcleos carregam ou acessam páginas no
 * mesmo ciclo global, as políticas usam ordenação interna monotônica (fila ou
 * sequência de acesso) para desempatar de forma 100% determinística.
 */
class IReplacementPolicy {
public:
    virtual ~IReplacementPolicy() = default;

    /**
     * @brief Seleciona o índice do quadro físico vítima para substituição.
     * Recebe referência não-const pois o algoritmo Clock limpa o bit
     * `referenced` durante a varredura circular.
     * @param frames       Vetor com o estado de todos os quadros físicos.
     * @param currentCycle Ciclo global atual da simulação.
     * @return Índice `frameId` escolhido como vítima, ou -1 se não houver quadro ocupado.
     */
    virtual int selectVictim(std::vector<FrameInfo>& frames,
                             uint64_t currentCycle) = 0;

    /** Notifica que uma página acabou de ser carregada no quadro `frameId`. */
    virtual void onPageLoad(int frameId, uint64_t currentCycle) = 0;

    /** Notifica que o quadro `frameId` sofreu um acesso (leitura, escrita ou fetch). */
    virtual void onPageAccess(int frameId, uint64_t currentCycle) = 0;

    /** Notifica que o quadro `frameId` foi liberado (ex.: término do processo dono). */
    virtual void onFrameReleased(int frameId) = 0;

    /** Reinicia o estado interno da política. */
    virtual void reset() = 0;

    /** Retorna o nome canônico da política ("FIFO", "LRU" ou "CLOCK"). */
    virtual std::string name() const = 0;

    /** Retorna o tipo enum da política. */
    virtual ReplacementPolicyType type() const = 0;
};

/**
 * @brief Política FIFO (First-In, First-Out).
 * Substitui sempre o quadro carregado há mais tempo; sujeita à Anomalia de Belady.
 */
class FIFOPolicy : public IReplacementPolicy {
private:
    std::deque<int> loadQueue_; ///< Ordem exata de entrada dos quadros ocupados

public:
    int selectVictim(std::vector<FrameInfo>& frames, uint64_t currentCycle) override;
    void onPageLoad(int frameId, uint64_t currentCycle) override;
    void onPageAccess(int frameId, uint64_t currentCycle) override;
    void onFrameReleased(int frameId) override;
    void reset() override;
    std::string name() const override;
    ReplacementPolicyType type() const override;
};

/**
 * @brief Política LRU (Least Recently Used).
 * Substitui o quadro cujo último acesso é o mais antigo, explorando localidade temporal.
 */
class LRUPolicy : public IReplacementPolicy {
private:
    std::vector<uint64_t> accessOrder_; ///< Carimbo monotônico de acesso por frameId
    uint64_t accessSeq_ = 0;            ///< Contador monotônico para desempate no mesmo ciclo

public:
    int selectVictim(std::vector<FrameInfo>& frames, uint64_t currentCycle) override;
    void onPageLoad(int frameId, uint64_t currentCycle) override;
    void onPageAccess(int frameId, uint64_t currentCycle) override;
    void onFrameReleased(int frameId) override;
    void reset() override;
    std::string name() const override;
    ReplacementPolicyType type() const override;
};

/**
 * @brief Política Clock / Segunda Chance (Tanenbaum, Cap. 3.4.5).
 * Varre os quadros circularmente com um ponteiro `clockHand_`: se `referenced`
 * estiver ativo, zera o bit e avança; caso contrário, seleciona o quadro como vítima.
 */
class ClockPolicy : public IReplacementPolicy {
private:
    size_t clockHand_ = 0; ///< Ponteiro circular do relógio

public:
    int selectVictim(std::vector<FrameInfo>& frames, uint64_t currentCycle) override;
    void onPageLoad(int frameId, uint64_t currentCycle) override;
    void onPageAccess(int frameId, uint64_t currentCycle) override;
    void onFrameReleased(int frameId) override;
    void reset() override;
    std::string name() const override;
    ReplacementPolicyType type() const override;
};

/**
 * @brief Factory que instancia a política de substituição correspondente ao enum.
 */
std::unique_ptr<IReplacementPolicy> createReplacementPolicy(ReplacementPolicyType type);

#endif // REPLACEMENT_POLICY_HPP
