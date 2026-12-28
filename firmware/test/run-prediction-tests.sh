#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host test of the questions to a prediction server and of reading its answers.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
c=firmware/components/prediction
${CXX:-c++} -std=c++20 -O1 -Wall -Wextra -Werror ${CUF_TEST_FLAGS:-} -I$c/include -Ifirmware/test \
  firmware/test/prediction_test.cpp $c/src/predict_api.cpp -o "$tmp/test"
"$tmp/test" "$@"
