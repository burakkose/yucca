#!/usr/bin/env bash
set -euo pipefail

threshold="${YUCCA_COVERAGE_THRESHOLD:-100.0}"
root_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${root_dir}/build/coverage"
profile_pattern="${build_dir}/yucca-%p.profraw"
profile_data="${build_dir}/yucca.profdata"
test_binary="${build_dir}/bin/yucca_core_tests"
summary_json="${build_dir}/coverage.json"

coverage_compiler="${YUCCA_COVERAGE_CXX:-}"
if [[ -z "${coverage_compiler}" ]]; then
    for candidate in clang++-21 clang++-20 clang++ clang; do
        if command -v "${candidate}" >/dev/null; then
            coverage_compiler="${candidate}"
            break
        fi
    done
fi

if [[ -z "${coverage_compiler}" ]]; then
    echo "No Clang C++ compiler found for LLVM coverage" >&2
    exit 1
fi

rm -rf "${build_dir}"
cmake --preset coverage -DCMAKE_CXX_COMPILER="${coverage_compiler}"
cmake --build --preset coverage --parallel "${JOBS:-$(nproc 2>/dev/null || echo 4)}"

rm -f "${build_dir}"/*.profraw "${profile_data}" "${summary_json}"
LLVM_PROFILE_FILE="${profile_pattern}" ctest --preset coverage --output-on-failure

llvm-profdata merge -sparse "${build_dir}"/*.profraw -o "${profile_data}"
llvm-cov export \
    "${test_binary}" \
    -instr-profile="${profile_data}" \
    -ignore-filename-regex='(/tests/|/build/|/usr/)' \
    > "${summary_json}"

actual="$(
    python3 - "${summary_json}" <<'PY'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as handle:
    report = json.load(handle)

covered = 0
count = 0
for file_entry in report["data"][0]["files"]:
    filename = file_entry["filename"]
    if "/modules/core/" not in filename and "/modules/runtime/" not in filename:
        continue
    summary = file_entry["summary"]["lines"]
    covered += int(summary["covered"])
    count += int(summary["count"])

if count == 0:
    raise SystemExit("no core/runtime lines were found in the coverage report")

print(f"{covered * 100.0 / count:.2f}")
PY
)"

llvm-cov report \
    "${test_binary}" \
    -instr-profile="${profile_data}" \
    -ignore-filename-regex='(/tests/|/build/|/usr/)'

python3 - "${actual}" "${threshold}" <<'PY'
import sys

actual = float(sys.argv[1])
threshold = float(sys.argv[2])
if actual < threshold:
    raise SystemExit(
        f"core/runtime line coverage {actual:.2f}% is below required {threshold:.2f}%"
    )

print(f"core/runtime line coverage {actual:.2f}% meets required {threshold:.2f}%")
PY
