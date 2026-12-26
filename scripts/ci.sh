#!/usr/bin/env bash
# The Linux jobs of .github/workflows/ci.yml, for a local run (WSL). Keep the two in step. Needs on Ubuntu:
#   sudo apt-get install -y gcc clang libc6-dev python3-venv spirv-tools libvulkan-dev libvulkan-memory-allocator-dev
# The Python packages go into a venv outside the tree. The Windows job (launcher, C++ tests) is not here.
set -euo pipefail
cd "$(dirname "$0")/.."

for tool in cc gcc clang python3 spirv-val; do
  command -v "$tool" >/dev/null || { echo "ci.sh: $tool is missing, see the head of scripts/ci.sh" >&2; exit 1; }
done

venv="${XDG_CACHE_HOME:-$HOME/.cache}/lumen-ci/venv"
[ -x "$venv/bin/python" ] || python3 -m venv "$venv"
. "$venv/bin/activate"
python -m pip install -q -r tools/requirements.txt flatbuffers
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT

run() { echo "== $*"; "$@"; }

run python tools/check_content.py
run python tests/settings_doc_check.py
run python tools/ci/validate_translation.py
run cc -O2 -Wall -pthread -I runtime tests/report_trace_check.c runtime/report_ring.c -o "$out/report_trace_check"
run "$out/report_trace_check"
run clang -O2 -Wall -I runtime tests/input_actions_check.c runtime/input_actions.c runtime/input_map.c -lm -o "$out/input_actions_check"
run "$out/input_actions_check"
if [ -f tests/profile_lock_check.c ]; then
  run cc -O2 -Wall -I runtime tests/profile_lock_check.c -o "$out/profile_lock_check"
  (cd "$out" && run ./profile_lock_check)
fi

for cc in gcc clang; do
  run env CC=$cc python tests/sg_plan_check.py
  run env CC=$cc python tests/fg_camera_check.py
done
if [ -f tests/compute_build_check.py ]; then run env CC=clang python tests/compute_build_check.py; fi
run python tests/spirv_scan_test.py
run python tests/spirv_scan.py --headers --val --target-env vulkan1.3
run python tests/spirv_layers_test.py
run python tests/shader_records_test.py --vma /usr/include

for t in exefs_patches_test release_licenses_test game_profile_test trpfd_unlist_check extract_game_romfs_test \
         pack_shader_cache_test report_collect_test updater_test prepare_za_test make_za_icons_test \
         za_icons_styles_test make_za_places_test; do
  run python "tests/$t.py"
done

export CC=clang
for t in flags_check "fpform_check 10000" fcmp_cond_check tbl_check excl_mt spin_waits_test za_timing_check \
         "unknown_check --cc clang" "trpfd_merge_check --clang clang" verify_za_fps_sites_test; do
  read -r name args <<<"$t"
  run python "tests/$name.py" $args
done

# CI runs these under Python 3.14 with their own requirements.
run python -m pip install -q -r tools/requirements-py314.txt
for t in za_recon_test ncz_test za_dlc_test; do run python "tests/$t.py"; done

echo "ci.sh: all Linux checks passed"
