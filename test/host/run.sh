#!/bin/sh
# Builds and runs the host tests on C++11, 14 and 17 with warnings as errors.
set -e
cd "$(dirname "$0")"
for std in c++11 c++14 c++17; do
  echo "== $std"
  g++ -std=$std -Wall -Wextra -Werror -Wshadow -Wconversion -Wno-sign-conversion -O1 -o /tmp/pbc_test_$std test_core.cpp
  /tmp/pbc_test_$std
done
