#ifndef REPORTER_CSV_HPP
#define REPORTER_CSV_HPP

#include "../core/kernel.hpp"
#include <iostream>
#include <ostream>
#include <string>

/**
 * ============================================================================
 * @brief Exportador de Relatórios e Logs CSV (ReporterCSV)
 * ============================================================================
 * Gera os artefatos padronizados de saída da simulação multicore:
 * - `output.dat`    : relatório textual legível (evolução do baseline).
 * - `summary.csv`   : 1 linha por cenário (suporta modo create ou append).
 * - `processes.csv` : detalhamento completo por PID.
 * - `cores.csv`     : detalhamento completo por núcleo físico.
 * - `timeline.csv`  : eventos `(cycle, core_id, pid, state)` quando `--trace`.
 *
 * Os nomes exatos das colunas de cada CSV estão congelados em `docs/interfaces.md`.
 */
class ReporterCSV {
public:
    /** Exporta o relatório textual legível `output.dat`. */
    static bool writeOutputDat(const std::string& filePath,
                               const SimulationResult& result);

    /**
     * @brief Exporta a linha resumo do cenário para `summary.csv`.
     * @param append Se true e o arquivo já existir (não vazio), anexa sem repetir cabeçalho.
     */
    static bool writeSummaryCSV(const std::string& filePath,
                                const SimulationResult& result,
                                bool append = false);

    /** Exporta o detalhamento por processo para `processes.csv`. */
    static bool writeProcessesCSV(const std::string& filePath,
                                  const SimulationResult& result);

    /** Exporta o detalhamento por núcleo para `cores.csv`. */
    static bool writeCoresCSV(const std::string& filePath,
                              const SimulationResult& result);

    /** Exporta a linha do tempo ciclo-a-ciclo para `timeline.csv` (Diagrama de Gantt). */
    static bool writeTimelineCSV(const std::string& filePath,
                                 const SimulationResult& result);

    /**
     * @brief Exporta todos os arquivos (`output.dat`, `summary.csv`, `processes.csv`,
     * `cores.csv` e, se `result.config.traceEnabled`, `timeline.csv`) em `outputDir`.
     * Cria `outputDir` se necessário.
     */
    static bool exportAll(const std::string& outputDir,
                          const SimulationResult& result,
                          bool appendSummary = false);

    /** Imprime um resumo legível no terminal (stdout ou outro stream). */
    static void printConsoleSummary(const SimulationResult& result,
                                    std::ostream& out = std::cout);
};

#endif // REPORTER_CSV_HPP
