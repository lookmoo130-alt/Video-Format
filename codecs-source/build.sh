#!/bin/bash
# codecs.wasm + codecs.js from glue.c, worker.js and the libraries made by build-libs.sh. Usage: build.sh <folder with prefix/>
set -e; H=$(cd "$(dirname "$0")" && pwd); P=$1/prefix
emcc -O3 -msimd128 -I$P/include $H/glue.c -L$P/lib -lavformat -lavcodec -lswresample -lswscale -lavutil -lmp3lame -lz -o $H/codecs.js \
 -sMODULARIZE=1 -sEXPORT_NAME=Codecs -sENVIRONMENT=worker -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2147483648 -sINITIAL_MEMORY=33554432 -sTOTAL_STACK=2097152 -sFILESYSTEM=0 -sINCOMING_MODULE_JS_API=instantiateWasm,readAt -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPF32,HEAPF64,HEAP32 -sNO_EXIT_RUNTIME=1 -sASSERTIONS=0
cat $H/worker.js >> $H/codecs.js
