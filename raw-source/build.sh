#!/bin/bash
# Links raw.wasm + raw.js. $1: the folder given to build-libs.sh, which has to run first
set -e; here=$(cd "$(dirname "$0")" && pwd); W=$(cd "$1" && pwd); O=$W/obj; R=$W/LibRaw-LibRaw-75d1532
em++ -O3 -msimd128 -DNDEBUG -fexceptions -w -DUSE_ZLIB -DUSE_JPEG -DNO_LCMS -DLIBRAW_NOTHREADS -I"$R" -I"$W/libjpeg-turbo-2.1.5" -I"$W/bjpg" -I"$O/inc" -I"$W/libjxl-0.7.0/lib/include" -I"$W/../prefix/include" "$here/glue.cpp" "$O/libraws.a" "$W/bjpg/libjpeg.a" "$W/../prefix/lib/libz.a" -o "$O/raw.js" \
  -sMODULARIZE=1 -sEXPORT_NAME=RawModule -sENVIRONMENT=worker -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2147483648 -sINITIAL_MEMORY=33554432 -sTOTAL_STACK=2097152 -sFILESYSTEM=0 -sABORTING_MALLOC=0 -sINCOMING_MODULE_JS_API=instantiateWasm -sEXPORTED_RUNTIME_METHODS=HEAPU8 -sNO_EXIT_RUNTIME=1 -sASSERTIONS=0
cat "$O/raw.js" "$here/worker.js" > "$here/raw.js"; cp "$O/raw.wasm" "$here/raw.wasm"; ls -la "$here"/raw.*
