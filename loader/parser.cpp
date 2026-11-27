#include "parser.hpp"
#include "clock_core.hpp"
#include "metrics.hpp"
#include "../src/defines.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace {

std::string trimWhitespace(const std::string& str) {
    auto first = std::find_if(str.begin(), str.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    });
    auto last = std::find_if(str.rbegin(), str.rend(), [](unsigned char ch) {
        return !std::isspace(ch);
    }).base();
    if (first >= last) {
        return "";
    }
    return std::string(first, last);
}

std::string toLowerASCII(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

void parseCommentDirectives(const std::string& comentario, JobData& outJob) {
    std::istringstream iss(comentario);
    std::string token;
    while (iss >> token) {
        std::string lower = toLowerASCII(token);
        if (lower == "@priority") {
            std::string valStr;
            if (iss >> valStr) {
                try {
                    int prio = std::stoi(valStr);
                    outJob.priority = std::clamp(prio, MIN_PRIORITY, MAX_PRIORITY);
                } catch (const std::exception&) {
                    // Ignora diretiva malformada mantendo compatibilidade
                }
            }
        } else if (lower == "@burst") {
            std::string valStr;
            if (iss >> valStr) {
                try {
                    long long burstVal = std::stoll(valStr);
                    if (burstVal > 0) {
                        outJob.estimatedBurst = static_cast<uint32_t>(burstVal);
                        outJob.hasExplicitBurst = true;
                    } else {
                        outJob.estimatedBurst = 0;
                        outJob.hasExplicitBurst = false;
                    }
                } catch (const std::exception&) {
                    // Ignora diretiva malformada mantendo compatibilidade
                }
            }
        }
    }
}

std::string resolveManifestEntryPath(const std::filesystem::path& manifestDir,
                                     const std::string& rawPath) {
    std::filesystem::path entry(rawPath);
    if (entry.is_absolute()) {
        return entry.string();
    }

    if (!manifestDir.empty()) {
        std::filesystem::path relativeToManifest = manifestDir / entry;
        std::error_code ec;
        if (std::filesystem::exists(relativeToManifest, ec)) {
            return relativeToManifest.lexically_normal().string();
        }
    }

    std::error_code ec;
    if (std::filesystem::exists(entry, ec)) {
        return entry.lexically_normal().string();
    }

    // Fallback: se não existir em nenhum dos dois, retorna caminho relativo ao manifesto
    // (se houver diretório do manifesto) para mensagem de erro clara.
    if (!manifestDir.empty()) {
        return (manifestDir / entry).lexically_normal().string();
    }
    return rawPath;
}

} // namespace

bool JobParser::carregarArquivo(const std::string& caminho, JobData& outJob) {
    std::ifstream arquivo(caminho);
    if (!arquivo.is_open()) {
        std::cerr << "Erro: Nao foi possivel abrir o arquivo " << caminho << std::endl;
        return false;
    }

    outJob.nomeArquivo = caminho;
    outJob.instrucoes.clear();
    outJob.variaveis.clear();
    outJob.priority = DEFAULT_PRIORITY;
    outJob.estimatedBurst = 0;
    outJob.hasExplicitBurst = false;

    std::string linha;
    bool inDataSection = false;

    while (std::getline(arquivo, linha)) {
        // Antes de descartar comentários `// ...`, extrai diretivas @priority / @burst
        size_t posComentario = linha.find("//");
        if (posComentario != std::string::npos) {
            std::string comentario = linha.substr(posComentario + 2);
            parseCommentDirectives(comentario, outJob);
            linha = linha.substr(0, posComentario);
        }

        // Limpa espaços em branco nas pontas
        linha = trimWhitespace(linha);

        if (linha.empty()) {
            continue;
        }

        // Permite separação explícita de variáveis (.data / .text)
        std::string lowerLine = toLowerASCII(linha);
        if (lowerLine == ".data") {
            inDataSection = true;
            continue;
        } else if (lowerLine == ".text") {
            inDataSection = false;
            continue;
        }

        if (!inDataSection) {
            // Lê a instrução (esperado um valor em Hexadecimal)
            try {
                uint16_t inst = static_cast<uint16_t>(std::stoul(linha, nullptr, 16));
                outJob.instrucoes.push_back(inst);
            } catch (const std::exception&) {
                std::cerr << "[JobParser] Erro ao converter instrucao no arquivo " << caminho << ": " << linha << std::endl;
                return false;
            }
        } else {
            // Para as variáveis, assumimos o formato "endereco_relativo valor" ou apenas "valor"
            std::stringstream ss(linha);
            std::string part1, part2;
            ss >> part1;

            try {
                if (ss >> part2) {
                    // Possui endereço e valor
                    uint16_t addr = static_cast<uint16_t>(std::stoul(part1, nullptr, 16));
                    uint16_t val  = static_cast<uint16_t>(std::stoul(part2, nullptr, 16));
                    outJob.variaveis.push_back({addr, val});
                } else {
                    // Possui só o valor: aloca no espaço seguro após as instruções
                    uint16_t val  = static_cast<uint16_t>(std::stoul(part1, nullptr, 16));
                    uint16_t addr = static_cast<uint16_t>(outJob.instrucoes.size() + outJob.variaveis.size());
                    outJob.variaveis.push_back({addr, val});
                }
            } catch (const std::exception&) {
                std::cerr << "[JobParser] Erro ao converter variavel no arquivo " << caminho << ": " << linha << std::endl;
                return false;
            }
        }
    }

    arquivo.close();
    return true;
}

bool JobParser::carregarManifesto(const std::string& caminhoManifesto,
                                  std::vector<JobData>& outJobs) {
    std::ifstream arquivo(caminhoManifesto);
    if (!arquivo.is_open()) {
        std::cerr << "[JobParser] Erro: Nao foi possivel abrir o manifesto "
                  << caminhoManifesto << std::endl;
        return false;
    }

    outJobs.clear();
    const std::filesystem::path manifestDir =
        std::filesystem::path(caminhoManifesto).parent_path();

    std::string linha;
    int lineNum = 0;
    bool firstDataLine = true;

    while (std::getline(arquivo, linha)) {
        ++lineNum;

        // Remove comentários `#` e `//`
        size_t posHash = linha.find('#');
        if (posHash != std::string::npos) {
            linha = linha.substr(0, posHash);
        }
        size_t posSlash = linha.find("//");
        if (posSlash != std::string::npos) {
            linha = linha.substr(0, posSlash);
        }

        linha = trimWhitespace(linha);
        if (linha.empty()) {
            continue;
        }

        // Separa colunas por vírgula: caminho_arquivo[,priority[,burst]]
        std::vector<std::string> fields;
        std::stringstream ss(linha);
        std::string item;
        while (std::getline(ss, item, ',')) {
            fields.push_back(trimWhitespace(item));
        }

        if (fields.empty() || fields[0].empty()) {
            continue;
        }

        // Ignora cabeçalho CSV opcional na primeira linha útil (ex.: "file,priority,burst")
        if (firstDataLine) {
            firstDataLine = false;
            std::string col0Lower = toLowerASCII(fields[0]);
            if (col0Lower == "file" || col0Lower == "path" ||
                col0Lower == "job" || col0Lower == "caminho" ||
                col0Lower == "caminho_arquivo") {
                continue;
            }
        }

        const std::string resolvedPath = resolveManifestEntryPath(manifestDir, fields[0]);
        JobData job;
        if (!carregarArquivo(resolvedPath, job)) {
            std::cerr << "[JobParser] Falha ao carregar job listado na linha "
                      << lineNum << " do manifesto " << caminhoManifesto << std::endl;
            return false;
        }

        // Sobrescrita opcional de prioridade via manifesto
        if (fields.size() >= 2 && !fields[1].empty()) {
            try {
                int prio = std::stoi(fields[1]);
                job.priority = std::clamp(prio, MIN_PRIORITY, MAX_PRIORITY);
            } catch (const std::exception&) {
                std::cerr << "[JobParser] Prioridade invalida na linha " << lineNum
                          << " do manifesto: " << fields[1] << std::endl;
                return false;
            }
        }

        // Sobrescrita opcional de burst via manifesto
        if (fields.size() >= 3 && !fields[2].empty()) {
            try {
                long long burstVal = std::stoll(fields[2]);
                if (burstVal > 0) {
                    job.estimatedBurst = static_cast<uint32_t>(burstVal);
                    job.hasExplicitBurst = true;
                }
            } catch (const std::exception&) {
                std::cerr << "[JobParser] Burst invalido na linha " << lineNum
                          << " do manifesto: " << fields[2] << std::endl;
                return false;
            }
        }

        job.id = static_cast<int>(outJobs.size()) + 1;
        outJobs.push_back(std::move(job));
    }

    if (outJobs.empty()) {
        std::cerr << "[JobParser] Manifesto vazio ou sem jobs validos: "
                  << caminhoManifesto << std::endl;
        return false;
    }

    return true;
}

int JobParser::lerDisco(uint16_t dadoBuscado, const std::vector<uint16_t>& disco) {
    // Simula a busca sequencial no disco
    // Cada setor lido adiciona uma penalidade de 50 ciclos de clock
    int setoresPercorridos = 0;

    for (uint16_t dado : disco) {
        setoresPercorridos++;
        if (dado == dadoBuscado) {
            break; // Dado encontrado
        }
    }

    // Registra a latência e o acesso no motor de relógio e na telemetria
    ClockCore::tickDisco(setoresPercorridos);
    MetricsTracker::registrarAcessoDisco();

    // Retorna o total de ciclos gastos na operação
    return setoresPercorridos * 50;
}
