#include "loader/batch_manager.hpp"
#include "loader/parser.hpp"
#include "src/core/kernel.hpp"
#include "src/core/sim_config.hpp"
#include "src/defines.hpp"
#include "src/metrics/reporter_csv.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string toLowerASCII(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

void printHelp(const char* progName) {
    std::cout
        << "Uso: " << progName << " [opcoes] [job1.txt job2.txt ...]\n\n"
        << "Simulador Multicore RISC 16-bits + Gerenciamento de Memoria (Modelo Tanenbaum)\n\n"
        << "Opcoes de Arquitetura e Escalonamento:\n"
        << "  --cores N                  Numero de nucleos SMP [1..64] (padrao: 4)\n"
        << "  --policy P                 Politica: fcfs | sjn | rr | priority (padrao: fcfs)\n"
        << "  --mode M                   Modo: non-preemptive (np) | preemptive (p) (padrao: non-preemptive)\n"
        << "  --quantum Q                Quantum em ciclos RUNNING no modo preemptivo (padrao: 15)\n"
        << "  --no-aging                 Desativa aging na politica priority preemptiva\n"
        << "  --aging-interval K         Ciclos em READY para promocao por aging (padrao: 30)\n"
        << "  --cs-cost C                Custo em ciclos de cada troca de contexto (padrao: 4)\n\n"
        << "Opcoes de Memoria Virtual (Modelo Tanenbaum):\n"
        << "  --mem-policy P             Substituicao de paginas: fifo | lru | clock (padrao: lru)\n"
        << "  --frames M                 Numero de quadros fisicos no pool compartilhado (padrao: 64)\n"
        << "  --offset-bits B            Bits de deslocamento interno [1..12] (padrao: 4 -> 16 palavras/bloco)\n"
        << "  --pf-cost P                Penalidade em ciclos de page fault / swap-in (padrao: 20)\n"
        << "  --wb-cost W                Penalidade adicional de dirty write-back (padrao: 20)\n\n"
        << "Opcoes de Entrada, Saida e Validacao:\n"
        << "  --batch <manifesto|dir>    Arquivo manifesto (.list/.csv) ou diretorio com arquivos .txt\n"
        << "  --out-dir <dir>            Diretorio de saida para logs/CSVs (padrao: results/last_run)\n"
        << "  --append-summary <csv>     Anexa linha resumo neste arquivo CSV consolidado\n"
        << "  --trace                    Gera timeline.csv (ciclo a ciclo para Diagrama de Gantt)\n"
        << "  --self-check               Compara R0..R7, PC e memoria final com o baseline single-core original\n"
        << "  --legacy                   Executa BatchManager single-core original do baseline\n"
        << "  --quiet                    Suprime resumo detalhado no stdout\n"
        << "  -h, --help                 Exibe esta mensagem de ajuda\n\n"
        << "Se nenhum --batch nem arquivo posicional for informado, executa o lote de regressao:\n"
        << "  tests/job1_soma.txt tests/job2_vetor.txt tests/job3_loop.txt\n";
}

bool parseUInt32(const std::string& optName, const std::string& valStr, uint32_t& out) {
    try {
        size_t pos = 0;
        long long v = std::stoll(valStr, &pos, 10);
        if (pos != valStr.size() || v < 0) {
            std::cerr << "Erro: valor invalido para " << optName << ": " << valStr << "\n";
            return false;
        }
        out = static_cast<uint32_t>(v);
        return true;
    } catch (const std::exception&) {
        std::cerr << "Erro: valor numerico invalido para " << optName << ": " << valStr << "\n";
        return false;
    }
}

bool parseSchedulingPolicy(const std::string& raw, SchedulingPolicy& out) {
    const std::string s = toLowerASCII(raw);
    if (s == "fcfs") {
        out = SchedulingPolicy::FCFS;
        return true;
    }
    if (s == "sjn" || s == "srtn") {
        out = SchedulingPolicy::SJN;
        return true;
    }
    if (s == "rr" || s == "round-robin" || s == "round_robin") {
        out = SchedulingPolicy::RR;
        return true;
    }
    if (s == "priority" || s == "prio" || s == "prioridade") {
        out = SchedulingPolicy::PRIORITY;
        return true;
    }
    return false;
}

bool parseExecutionMode(const std::string& raw, ExecutionMode& out) {
    const std::string s = toLowerASCII(raw);
    if (s == "non-preemptive" || s == "non_preemptive" || s == "np") {
        out = ExecutionMode::NON_PREEMPTIVE;
        return true;
    }
    if (s == "preemptive" || s == "p") {
        out = ExecutionMode::PREEMPTIVE;
        return true;
    }
    return false;
}

bool parseMemPolicy(const std::string& raw, ReplacementPolicyType& out) {
    const std::string s = toLowerASCII(raw);
    if (s == "fifo") {
        out = ReplacementPolicyType::FIFO;
        return true;
    }
    if (s == "lru") {
        out = ReplacementPolicyType::LRU;
        return true;
    }
    if (s == "clock" || s == "second-chance" || s == "second_chance") {
        out = ReplacementPolicyType::CLOCK;
        return true;
    }
    return false;
}

bool collectJobsFromBatchSource(const std::string& batchPath,
                                std::vector<JobData>& outJobs) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(batchPath);

    if (!fs::exists(p, ec)) {
        std::cerr << "Erro: caminho --batch nao encontrado: " << batchPath << "\n";
        return false;
    }

    if (fs::is_directory(p, ec)) {
        std::vector<fs::path> txtFiles;
        for (const auto& entry : fs::directory_iterator(p, ec)) {
            if (ec) {
                break;
            }
            if (entry.is_regular_file(ec) &&
                toLowerASCII(entry.path().extension().string()) == ".txt") {
                txtFiles.push_back(entry.path());
            }
        }
        std::sort(txtFiles.begin(), txtFiles.end(),
                  [](const fs::path& a, const fs::path& b) {
                      return a.filename().string() < b.filename().string();
                  });

        if (txtFiles.empty()) {
            std::cerr << "Erro: nenhum arquivo .txt encontrado em " << batchPath << "\n";
            return false;
        }

        for (const auto& filePath : txtFiles) {
            JobData job;
            if (!JobParser::carregarArquivo(filePath.string(), job)) {
                return false;
            }
            job.id = static_cast<int>(outJobs.size()) + 1;
            outJobs.push_back(std::move(job));
        }
        return true;
    }

    std::vector<JobData> manifestJobs;
    if (!JobParser::carregarManifesto(batchPath, manifestJobs)) {
        return false;
    }
    for (auto& j : manifestJobs) {
        j.id = static_cast<int>(outJobs.size()) + 1;
        outJobs.push_back(std::move(j));
    }
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    SimConfig config;
    config.outputDir = "results/last_run";

    std::string batchSource;
    std::string appendSummaryPath;
    std::vector<std::string> positionalFiles;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        std::string inlineVal;
        bool hasInlineVal = false;

        if (arg.rfind("--", 0) == 0) {
            size_t eqPos = arg.find('=');
            if (eqPos != std::string::npos) {
                inlineVal = arg.substr(eqPos + 1);
                arg = arg.substr(0, eqPos);
                hasInlineVal = true;
            }
        }

        auto requireValue = [&](const std::string& optName, std::string& outVal) -> bool {
            if (hasInlineVal) {
                outVal = inlineVal;
                return true;
            }
            if (i + 1 >= argc) {
                std::cerr << "Erro: opcao " << optName << " requer um argumento.\n";
                return false;
            }
            outVal = argv[++i];
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            printHelp(argv[0]);
            return 0;
        } else if (arg == "--cores") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.numCores)) {
                return 1;
            }
            if (config.numCores < 1 || config.numCores > 64) {
                std::cerr << "Erro: --cores deve estar entre 1 e 64.\n";
                return 1;
            }
        } else if (arg == "--policy") {
            std::string v;
            if (!requireValue(arg, v) || !parseSchedulingPolicy(v, config.schedPolicy)) {
                std::cerr << "Erro: politica invalida '" << v
                          << "'. Use: fcfs | sjn | rr | priority.\n";
                return 1;
            }
        } else if (arg == "--mode") {
            std::string v;
            if (!requireValue(arg, v) || !parseExecutionMode(v, config.execMode)) {
                std::cerr << "Erro: modo invalido '" << v
                          << "'. Use: non-preemptive (np) | preemptive (p).\n";
                return 1;
            }
        } else if (arg == "--quantum") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.quantum)) {
                return 1;
            }
            if (config.quantum < 1) {
                std::cerr << "Erro: --quantum deve ser >= 1.\n";
                return 1;
            }
        } else if (arg == "--no-aging") {
            config.agingEnabled = false;
        } else if (arg == "--aging-interval") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.agingInterval)) {
                return 1;
            }
            if (config.agingInterval < 1) {
                std::cerr << "Erro: --aging-interval deve ser >= 1.\n";
                return 1;
            }
        } else if (arg == "--cs-cost") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.contextSwitchCost)) {
                return 1;
            }
        } else if (arg == "--mem-policy") {
            std::string v;
            if (!requireValue(arg, v) || !parseMemPolicy(v, config.memPolicy)) {
                std::cerr << "Erro: politica de memoria invalida '" << v
                          << "'. Use: fifo | lru | clock.\n";
                return 1;
            }
        } else if (arg == "--frames") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.numFrames)) {
                return 1;
            }
        } else if (arg == "--offset-bits") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.offsetBits)) {
                return 1;
            }
            if (config.offsetBits < 1 || config.offsetBits > 12) {
                std::cerr << "Erro: --offset-bits deve estar entre 1 e 12.\n";
                return 1;
            }
        } else if (arg == "--pf-cost") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.pageFaultCost)) {
                return 1;
            }
        } else if (arg == "--wb-cost") {
            std::string v;
            if (!requireValue(arg, v) || !parseUInt32(arg, v, config.writeBackCost)) {
                return 1;
            }
        } else if (arg == "--batch") {
            if (!requireValue(arg, batchSource)) {
                return 1;
            }
        } else if (arg == "--out-dir") {
            if (!requireValue(arg, config.outputDir)) {
                return 1;
            }
        } else if (arg == "--append-summary") {
            if (!requireValue(arg, appendSummaryPath)) {
                return 1;
            }
            config.appendSummary = true;
        } else if (arg == "--trace") {
            config.traceEnabled = true;
        } else if (arg == "--self-check") {
            config.selfCheckEnabled = true;
        } else if (arg == "--legacy") {
            config.legacyMode = true;
        } else if (arg == "--quiet") {
            quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "Erro: opcao desconhecida: " << arg
                      << " (use --help para ver opcoes)\n";
            return 1;
        } else {
            positionalFiles.push_back(arg);
        }
    }

    // Validação cruzada de frames vs offsetBits
    const uint32_t maxFrames = config.maxSupportedFrames();
    if (config.numFrames < 1 || config.numFrames > maxFrames) {
        std::cerr << "Erro: --frames deve estar entre 1 e " << maxFrames
                  << " (para offset-bits=" << config.offsetBits << ").\n";
        return 1;
    }

    // Carregamento da lista fixa de jobs em t=0
    std::vector<JobData> jobs;
    if (!batchSource.empty()) {
        if (!collectJobsFromBatchSource(batchSource, jobs)) {
            return 1;
        }
    }

    for (const auto& filePath : positionalFiles) {
        JobData job;
        if (!JobParser::carregarArquivo(filePath, job)) {
            return 1;
        }
        job.id = static_cast<int>(jobs.size()) + 1;
        jobs.push_back(std::move(job));
    }

    if (jobs.empty()) {
        const std::vector<std::string> defaultJobs = {
            "tests/job1_soma.txt",
            "tests/job2_vetor.txt",
            "tests/job3_loop.txt"
        };
        for (const auto& filePath : defaultJobs) {
            JobData job;
            if (!JobParser::carregarArquivo(filePath, job)) {
                return 1;
            }
            job.id = static_cast<int>(jobs.size()) + 1;
            jobs.push_back(std::move(job));
        }
    }

    config.batchFiles.clear();
    config.batchFiles.reserve(jobs.size());
    for (const auto& j : jobs) {
        config.batchFiles.push_back(j.nomeArquivo);
    }

    // Modo legado single-core (baseline original)
    if (config.legacyMode) {
        BatchManager::executarLote(config.batchFiles);
        return 0;
    }

    // Modo Multicore Determinístico + Memória Tanenbaum
    Kernel kernel(config);
    if (!kernel.loadBatchFromJobs(jobs)) {
        std::cerr << "Erro: falha ao carregar lote de jobs no Kernel.\n";
        return 1;
    }

    const SimulationResult result = kernel.run();

    // Exportação dos relatórios e CSVs
    namespace fs = std::filesystem;
    const fs::path defaultSummaryPath =
        (config.outputDir.empty() ? fs::path("results/last_run") : fs::path(config.outputDir)) / "summary.csv";

    bool appendIsSameFile = false;
    if (!appendSummaryPath.empty()) {
        std::error_code ec;
        appendIsSameFile =
            (fs::weakly_canonical(fs::path(appendSummaryPath), ec) ==
             fs::weakly_canonical(defaultSummaryPath, ec));
    }

    if (!ReporterCSV::exportAll(config.outputDir, result, appendIsSameFile)) {
        std::cerr << "Erro: falha ao exportar relatorios para " << config.outputDir << "\n";
        return 1;
    }

    if (!appendSummaryPath.empty() && !appendIsSameFile) {
        if (!ReporterCSV::writeSummaryCSV(appendSummaryPath, result, /*append=*/true)) {
            std::cerr << "Erro: falha ao anexar summary em " << appendSummaryPath << "\n";
            return 1;
        }
    }

    if (!quiet) {
        ReporterCSV::printConsoleSummary(result, std::cout);
    }

    if (config.selfCheckEnabled && !result.selfCheckPassed) {
        std::cerr << "[SELF-CHECK FALHOU]\n" << result.selfCheckReport << "\n";
        return 2;
    }

    return 0;
}
