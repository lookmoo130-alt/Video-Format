#!/bin/bash
# h264.wasm + h264.js from glue.cpp, worker.js and the source of OpenH264 2.4.1. Usage: build.sh <folder of the source>
set -e; H=$(cd "$(dirname "$0")" && pwd); S=$1
em++ -O3 -msimd128 -ffast-math -fno-exceptions -fno-rtti -I$S/codec/api/wels -I$S/codec/common/inc -I$S/codec/encoder/core/inc -I$S/codec/encoder/plus/inc -I$S/codec/processing/interface -I$S/codec/processing/src/common -I$S/codec/processing/src $H/glue.cpp $(bash $H/list.sh $S) -o $H/h264.js \
 -sMODULARIZE=1 -sEXPORT_NAME=H264 -sENVIRONMENT=worker -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=1073741824 -sINITIAL_MEMORY=67108864 -sTOTAL_STACK=2097152 -sFILESYSTEM=0 -sINCOMING_MODULE_JS_API=instantiateWasm -sEXPORTED_RUNTIME_METHODS=HEAPU8 -sNO_EXIT_RUNTIME=1 -sASSERTIONS=0
cat $H/worker.js >> $H/h264.js
