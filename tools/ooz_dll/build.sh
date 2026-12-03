#!/bin/sh
# Builds ooz.dll from the ooz sources in ../ooz (git clone https://github.com/powzix/ooz).
cd "$(dirname "$0")"
# clang-cl from LLVM for Windows (set CLANG_CL if it is not on PATH)
MSYS_NO_PATHCONV=1 "${CLANG_CL:-clang-cl}" -nologo -O2 -LD -EHsc -mssse3 -Wno-everything -I../ooz ooz_dll.cpp ../ooz/bitknit.cpp ../ooz/lzna.cpp -Fe:ooz.dll
rm -f *.obj *.exp
