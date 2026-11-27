#ifndef PARSER_HPP
#define PARSER_HPP

#include "clock_types.hpp"
#include <string>
#include <vector>

/**
 * JobParser - Leitura de arquivos de jobs em lote (.txt), diretivas de metadados
 * (// @priority N, // @burst M), carregamento de manifestos de lote (.list/.csv)
 * e simulação de latência de Disco (modo legado).
 */
class JobParser {
public:
    /**
     * @brief Carrega um arquivo de job (.txt), extraindo instruções, variáveis e
     * metadados opcionais em comentários (`// @priority N`, `// @burst M`).
     * 100% retrocompatível com os jobs do baseline sem metadados.
     */
    static bool carregarArquivo(const std::string& caminho, JobData& outJob);

    /**
     * @brief Carrega um lote fixo a partir de um arquivo de manifesto (.list ou .csv).
     * Aceita linhas no formato `caminho_arquivo` ou `caminho_arquivo,priority,burst`,
     * ignorando linhas vazias e comentários iniciados por `#` ou `//`.
     * Resolve caminhos relativos ao diretório do manifesto ou ao CWD.
     */
    static bool carregarManifesto(const std::string& caminhoManifesto,
                                  std::vector<JobData>& outJobs);

    // Simula a leitura sequencial em disco com penalidade de 50 clocks por setor percorrido
    static int lerDisco(uint16_t dadoBuscado, const std::vector<uint16_t>& disco);
};

#endif // PARSER_HPP
