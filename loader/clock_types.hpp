#ifndef CLOCK_TYPES_HPP
#define CLOCK_TYPES_HPP

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

/**
 * JobData - Estrutura que armazena os dados brutos de um Job lido do arquivo .txt.
 * Estendida com metadados opcionais (// @priority N e // @burst M) mantendo
 * 100% de retrocompatibilidade com o baseline.
 */
struct JobData {
    int id = 0;
    std::string nomeArquivo;
    std::vector<uint16_t> instrucoes;
    std::vector<std::pair<uint16_t, uint16_t>> variaveis; // {endereco_relativo, valor}
    int priority            = 3;     // Prioridade (1 = mais alta .. 5 = mais baixa; padrão = 3)
    uint32_t estimatedBurst = 0;     // Estimativa de burst em ciclos (0 -> fallback para instrucoes.size())
    bool hasExplicitBurst   = false; // true se o arquivo declarou // @burst explicitamente
};

/**
 * JobMetrics - Estrutura consolidada com todas as métricas de execução de um Job (baseline legado)
 */
struct JobMetrics {
    int idJob;
    std::string nomeJob;
    uint32_t instrucoesExecutadas;
    uint32_t acessosRAM;
    uint32_t acessosDisco;
    uint32_t clockTotal;
    uint16_t pcFinal;
    uint16_t irFinal;
    uint16_t registradores[8]; // Estado de R0 até R7
    bool erroKernel;
};

#endif // CLOCK_TYPES_HPP
