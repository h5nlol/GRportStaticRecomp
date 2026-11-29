#!/bin/bash
# builds the desktop importer test harness with gcc into $1 (default: ./import_test.exe)
cd "$(dirname "$0")"
I=../app/src/main/cpp/import
gcc -O2 -Wall -Wno-unused-function -I$I -o "${1:-import_test.exe}" import_test.c $I/gr_import.c $I/gr_crypto.c
