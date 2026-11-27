# ==============================================================================
# Makefile - Simulador Multicore de Sistema Operacional & Memória Tanenbaum
# C++17 | Arquitetura RISC 16-bits | Núcleos SMP + MMU (FIFO/LRU/Clock)
# ==============================================================================

# Compilador e Flags
CXX       := g++
CXXFLAGS  := -std=c++17 -Wall -Wextra -Wpedantic -O2 -I. -Isrc
LDFLAGS   :=
PYTHON    := python3

# Diretórios
SRC_DIR     := src
CPU_DIR     := $(SRC_DIR)/cpu
REG_DIR     := $(CPU_DIR)/registers
ULA_DIR     := $(CPU_DIR)/ula
CONTROL_DIR := $(CPU_DIR)/control
MEM_DIR     := $(SRC_DIR)/memory
SCHED_DIR   := $(SRC_DIR)/scheduler
CORE_DIR    := $(SRC_DIR)/core
METRICS_DIR := $(SRC_DIR)/metrics
LOADER_DIR  := loader
TESTS_DIR   := src/cpu/test
BUILD_DIR   := build

# Executável principal
TARGET    := simulador

# Fontes dos módulos (excluindo main.cpp)
COMMON_SRCS := \
    $(SRC_DIR)/so.cpp \
    $(SRC_DIR)/memory.cpp \
    $(CONTROL_DIR)/control_unit.cpp \
    $(CPU_DIR)/cpu.cpp \
    $(REG_DIR)/register_bank.cpp \
    $(REG_DIR)/register_table.cpp \
    $(ULA_DIR)/ula.cpp \
    $(MEM_DIR)/replacement_policy.cpp \
    $(MEM_DIR)/mmu.cpp \
    $(SCHED_DIR)/scheduler.cpp \
    $(CORE_DIR)/core.cpp \
    $(CORE_DIR)/kernel.cpp \
    $(METRICS_DIR)/metrics_collector.cpp \
    $(METRICS_DIR)/reporter_csv.cpp \
    $(LOADER_DIR)/batch_manager.cpp \
    $(LOADER_DIR)/clock_core.cpp \
    $(LOADER_DIR)/metrics.cpp \
    $(LOADER_DIR)/parser.cpp \
    $(LOADER_DIR)/ram_loader.cpp \
    $(LOADER_DIR)/reporter.cpp

# Objetos correspondentes em build/
COMMON_OBJS := $(patsubst %.cpp, $(BUILD_DIR)/%.o, $(COMMON_SRCS))
MAIN_OBJ    := $(BUILD_DIR)/main.o

# Binários de testes (legados + novos)
TEST_ULA_BIN       := $(BUILD_DIR)/test_ula
TEST_REG_BIN       := $(BUILD_DIR)/test_registers
TEST_CPU_BIN       := $(BUILD_DIR)/test_cpu
TEST_CONTROL_BIN   := $(BUILD_DIR)/test_control_unit
TEST_MEM_BIN       := $(BUILD_DIR)/test_memoria
TEST_CPU_MEM_BIN   := $(BUILD_DIR)/test_cpu_memoria
TEST_MMU_BIN       := $(BUILD_DIR)/test_mmu
TEST_SCHED_BIN     := $(BUILD_DIR)/test_scheduler
TEST_MULTICORE_BIN := $(BUILD_DIR)/test_multicore

.PHONY: all run run_legacy test test_legacy test_all bench \
        test_ula test_registers test_cpu test_control_unit test_memoria test_cpu_memoria \
        test_mmu test_scheduler test_multicore clean help

# Target padrão
all: $(TARGET)

# ------------------------------------------------------------------------------
# Regra de Ligação do Executável Principal
# ------------------------------------------------------------------------------
$(TARGET): $(MAIN_OBJ) $(COMMON_OBJS)
	@echo "==> Ligando executável: $@"
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)
	@echo "==> Compilação concluída com sucesso: ./$(TARGET)"

# ------------------------------------------------------------------------------
# Regra Genérica para Objetos C++ (.cpp -> .o)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	@echo "==> Compilando: $<"
	$(CXX) $(CXXFLAGS) -c $< -o $@

# ------------------------------------------------------------------------------
# Execução do Simulador
# ------------------------------------------------------------------------------
run: $(TARGET)
	@echo "==> Executando $(TARGET) (4 núcleos, RR preemptivo, LRU, lote principal)..."
	@./$(TARGET) --cores 4 --policy rr --mode preemptive --quantum 15 --mem-policy lru --frames 64 --batch workloads/lote_principal/batch.list --out-dir results/last_run --self-check

run_legacy: $(TARGET)
	@echo "==> Executando $(TARGET) em modo legado (single-core baseline)..."
	@./$(TARGET) --legacy

# ------------------------------------------------------------------------------
# Testes Automatizados — Baseline (6 suítes legadas preservadas)
# ------------------------------------------------------------------------------
$(TEST_ULA_BIN): $(BUILD_DIR)/$(TESTS_DIR)/test_ula.o $(BUILD_DIR)/$(ULA_DIR)/ula.o
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_REG_BIN): $(BUILD_DIR)/$(TESTS_DIR)/test_registers.o $(BUILD_DIR)/$(REG_DIR)/register_bank.o $(BUILD_DIR)/$(REG_DIR)/register_table.o
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_CPU_BIN): $(BUILD_DIR)/$(TESTS_DIR)/test_cpu_integration.o $(COMMON_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_CONTROL_BIN): $(BUILD_DIR)/$(TESTS_DIR)/test_control_unit.o \
                      $(BUILD_DIR)/$(CONTROL_DIR)/control_unit.o \
                      $(BUILD_DIR)/$(SRC_DIR)/memory.o \
                      $(BUILD_DIR)/$(REG_DIR)/register_bank.o \
                      $(BUILD_DIR)/$(ULA_DIR)/ula.o
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_MEM_BIN): $(BUILD_DIR)/tests/teste_memoria.o $(BUILD_DIR)/$(SRC_DIR)/memory.o
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_CPU_MEM_BIN): $(BUILD_DIR)/tests/teste_cpu_memoria.o \
                      $(BUILD_DIR)/$(SRC_DIR)/memory.o \
                      $(BUILD_DIR)/$(CPU_DIR)/cpu.o \
                      $(BUILD_DIR)/$(CONTROL_DIR)/control_unit.o \
                      $(BUILD_DIR)/$(REG_DIR)/register_bank.o \
                      $(BUILD_DIR)/$(REG_DIR)/register_table.o \
                      $(BUILD_DIR)/$(ULA_DIR)/ula.o
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

# ------------------------------------------------------------------------------
# Testes Automatizados — Novos Módulos (MMU, Escalonadores, Multicore)
# ------------------------------------------------------------------------------
$(TEST_MMU_BIN): $(BUILD_DIR)/tests/test_mmu.o $(COMMON_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_SCHED_BIN): $(BUILD_DIR)/tests/test_scheduler.o $(COMMON_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(TEST_MULTICORE_BIN): $(BUILD_DIR)/tests/test_multicore.o $(COMMON_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

test_ula: $(TEST_ULA_BIN)
	@echo ""
	@echo "--- Executando Testes da ULA ---"
	@./$(TEST_ULA_BIN)

test_registers: $(TEST_REG_BIN)
	@echo ""
	@echo "--- Executando Testes dos Registradores ---"
	@./$(TEST_REG_BIN)

test_cpu: $(TEST_CPU_BIN)
	@echo ""
	@echo "--- Executando Teste de Integração da CPU ---"
	@./$(TEST_CPU_BIN)

test_control_unit: $(TEST_CONTROL_BIN)
	@echo ""
	@echo "--- Executando Testes da Unidade de Controle ---"
	@./$(TEST_CONTROL_BIN)

test_memoria: $(TEST_MEM_BIN)
	@echo ""
	@echo "--- Executando Testes de Memoria (Baseline) ---"
	@./$(TEST_MEM_BIN)

test_cpu_memoria: $(TEST_CPU_MEM_BIN)
	@echo ""
	@echo "--- Executando Testes CPU + Memoria (Baseline) ---"
	@./$(TEST_CPU_MEM_BIN)

test_mmu: $(TEST_MMU_BIN)
	@echo ""
	@echo "--- Executando Testes da MMU (Tanenbaum / FIFO / LRU / Clock / Belady) ---"
	@./$(TEST_MMU_BIN)

test_scheduler: $(TEST_SCHED_BIN)
	@echo ""
	@echo "--- Executando Testes dos Escalonadores (FCFS / SJN / RR / Prioridade+Aging) ---"
	@./$(TEST_SCHED_BIN)

test_multicore: $(TEST_MULTICORE_BIN)
	@echo ""
	@echo "--- Executando Testes de Integração Multicore + Métricas + Self-Check ---"
	@./$(TEST_MULTICORE_BIN)

test_legacy: test_registers test_ula test_control_unit test_cpu test_memoria test_cpu_memoria

# Executa TODAS as 9 suítes de testes (6 legadas + 3 novas)
test: test_legacy test_mmu test_scheduler test_multicore
	@echo ""
	@echo "========================================================"
	@echo "  TODAS AS 9 SUÍTES DE TESTES PASSARAM COM SUCESSO!     "
	@echo "========================================================"

test_all: test

# ------------------------------------------------------------------------------
# Benchmarks Completos e Geração de Gráficos IEEE (300 DPI PNG + PDF)
# ------------------------------------------------------------------------------
bench: $(TARGET)
	@echo "==> Executando matriz experimental completa (scripts/run_experiments.py)..."
	$(PYTHON) scripts/run_experiments.py
	@echo "==> Gerando gráficos padrão IEEE em results/figures/ (scripts/plot_results.py)..."
	$(PYTHON) scripts/plot_results.py
	@echo "==> Benchmarks e gráficos concluídos em results/!"

# ------------------------------------------------------------------------------
# Limpeza
# ------------------------------------------------------------------------------
clean:
	@echo "==> Limpando arquivos de build..."
	rm -rf $(BUILD_DIR) $(TARGET) output.dat log
	@echo "==> Limpeza concluída."

# ------------------------------------------------------------------------------
# Ajuda
# ------------------------------------------------------------------------------
help:
	@echo "Comandos disponíveis no Makefile:"
	@echo "  make                  - Compila o simulador multicore (./$(TARGET))"
	@echo "  make run              - Executa simulação padrão (4 cores, RR, LRU, self-check)"
	@echo "  make run_legacy       - Executa o simulador no modo legado single-core (baseline)"
	@echo "  make test             - Compila e executa todas as 9 suítes de testes"
	@echo "  make test_legacy      - Executa apenas as 6 suítes de testes do baseline"
	@echo "  make test_mmu         - Executa testes da MMU (Tanenbaum, FIFO/LRU/Clock, Belady)"
	@echo "  make test_scheduler   - Executa testes dos 4 escalonadores (preemptivo/não preemptivo)"
	@echo "  make test_multicore   - Executa testes de integração multicore + self-check"
	@echo "  make bench            - Executa matriz experimental completa e gera gráficos IEEE em results/"
	@echo "  make clean            - Remove binários e diretório build/"
	@echo "  make help             - Exibe esta mensagem de ajuda"
