#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")/../package"
tmp=$(mktemp -d)
trap 'rm -f "$tmp"/{dp,geni,adsp,modem,wave4,cpufreq}; rmdir "$tmp"' EXIT
flags=(-Wall -Wextra -Werror)
"${CC:-cc}" -std=c11 "${flags[@]}" tests/sheng_dp_core_host.c -o "$tmp/dp"
"${CC:-cc}" -std=c11 "${flags[@]}" tests/geni_i2c_host.c GeniI2c.c -o "$tmp/geni"
"${CC:-cc}" -std=c11 "${flags[@]}" tests/qcom_adsp_host.c QcomSmem.c QcomSmp2p.c QcomQmp.c QcomGlink.c QcomMdt.c QcomRpmh.c -o "$tmp/adsp"
"${CXX:-c++}" -std=c++17 "${flags[@]}" tests/wave4_host.cpp -o "$tmp/wave4"
"${CXX:-c++}" -std=c++17 "${flags[@]}" tests/cpufreq_host.cpp -o "$tmp/cpufreq"
"${CC:-cc}" -std=c11 "${flags[@]}" tests/xueying_modem_host.c FatVolume.c -o "$tmp/modem"
for test in dp geni adsp modem wave4 cpufreq; do "$tmp/$test"; done
