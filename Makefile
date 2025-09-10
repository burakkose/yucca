PRESET ?= dev
JOBS ?= $(shell nproc 2>/dev/null || echo 4)
BUILD_DIR = build/$(PRESET)

ifeq ($(V),1)
  CMAKE_BUILD_FLAGS = --verbose
else
  CMAKE_BUILD_FLAGS =
endif

CMAKE := cmake
CTEST := ctest

.PHONY: all configure build test test-core analyze sanitizers release coverage \
        format format-check windows-build windows-test windows-analyze \
        windows-ubsan windows-release clean help

all: test ## Configure, build, and test

configure: ## Configure the selected preset
	$(CMAKE) --preset $(PRESET)

build: configure ## Build the selected preset
	$(CMAKE) --build --preset $(PRESET) --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

test: build ## Run the selected preset tests
	$(CTEST) --preset $(PRESET) --output-on-failure

test-core: build ## Run core tests only
	$(CTEST) --preset $(PRESET) -R '^yucca\.core\.' --output-on-failure

analyze: ## Build with clang-tidy enabled (Linux)
	$(CMAKE) --preset analyze
	$(CMAKE) --build --preset analyze --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

sanitizers: ## Build and test with ASan/UBSan (Linux; ASan/TSan need Linux)
	$(CMAKE) --preset sanitizers
	$(CMAKE) --build --preset sanitizers --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)
	$(CTEST) --preset sanitizers --output-on-failure

release: ## Build optimized release binaries (host default compiler)
	$(CMAKE) --preset release
	$(CMAKE) --build --preset release --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

coverage: ## Run unit tests and enforce 100 percent core/runtime line coverage
	@scripts/coverage.sh

format: ## Apply clang-format to source files
	$(CMAKE) --preset dev
	$(CMAKE) --build --preset dev --target format-fix

format-check: ## Verify clang-format compliance
	$(CMAKE) --preset dev
	$(CMAKE) --build --preset dev --target format-check

# Windows targets. Native build uses clang from the LLVM-MinGW UCRT
# toolchain (auto-detects host arch: ARM64 on Surface / Snapdragon
# devices, x86_64 elsewhere). ASan / TSan are unavailable on
# Windows ARM64 because upstream LLVM compiler-rt does not ship
# runtimes for `aarch64-w64-windows-gnu`; UBSan is supported via
# `windows-ubsan`.

windows-build: ## Native Windows debug build with clang
	$(CMAKE) --preset windows-clang
	$(CMAKE) --build --preset windows-clang --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

windows-test: windows-build ## Native Windows debug build + test with clang
	$(CTEST) --preset windows-clang --output-on-failure

windows-release: ## Native Windows release build with clang
	$(CMAKE) --preset windows-clang-release
	$(CMAKE) --build --preset windows-clang-release --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

windows-analyze: ## Native Windows clang-tidy analysis
	$(CMAKE) --preset windows-analyze
	$(CMAKE) --build --preset windows-analyze --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

windows-ubsan: ## Native Windows UBSan build + test
	$(CMAKE) --preset windows-ubsan
	$(CMAKE) --build --preset windows-ubsan --parallel $(JOBS) $(CMAKE_BUILD_FLAGS)

clean: ## Remove the selected build tree
	$(CMAKE) --build --preset $(PRESET) --target clean 2>/dev/null || true
	rm -rf $(BUILD_DIR)

help: ## Show this help
	@printf '\nUsage: make [target] [PRESET=dev|coverage|analyze|sanitizers|release|windows-clang|windows-clang-release|windows-analyze|windows-ubsan] [JOBS=N] [V=1]\n\n'
	@awk 'BEGIN {FS = ":.*##"} /^[a-zA-Z_-]+:.*##/ \
	    { printf "  %-20s %s\n", $$1, $$2 }' $(MAKEFILE_LIST)
