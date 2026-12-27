#!/bin/bash
# Builds the libraries of raw.wasm. $1: folder with the unpacked sources: LibRaw 0.22.3, libjxl 0.7.0 (with the fixes that Ubuntu's 0.7.0-10.2ubuntu6.1 adds),
# highway 1.0.7, brotli 1.1.0, libjpeg-turbo 2.1.5, zlib 1.3 (its headers and libz.a in $1/../prefix). Emscripten 3.1.6. libraw.patch goes on top of LibRaw.
set -e; here=$(cd "$(dirname "$0")" && pwd); W=$(cd "$1" && pwd); O=$W/obj; mkdir -p "$O"
J=$W/libjxl-0.7.0; H=$W/highway-1.0.7; B=$W/google-brotli-ed738e8; T=$W/libjpeg-turbo-2.1.5; R=$W/LibRaw-LibRaw-75d1532; Z=$W/../prefix
FL="-O3 -msimd128 -DNDEBUG"
mkdir -p "$O/inc/jxl"; sed -e 's/@JPEGXL_MAJOR_VERSION@/0/;s/@JPEGXL_MINOR_VERSION@/7/;s/@JPEGXL_PATCH_VERSION@/0/' "$J/lib/jxl/version.h.in" > "$O/inc/jxl/version.h"; for f in jxl_export jxl_threads_export; do n=$(echo ${f%_export} | tr a-z A-Z); printf '#pragma once\n#define %s_EXPORT\n#define %s_DEPRECATED\n' "$n" "$n" > "$O/inc/jxl/$f.h"; done
list=$O/list; : > "$list"; add() { echo "$1|$2|$O/$3.o" >> "$list"; }
for f in $(sed -n '/set(JPEGXL_INTERNAL_SOURCES_DEC/,/^)/p' "$J/lib/jxl.cmake" | grep '\.cc'); do add "em++ -std=c++11 $FL -fno-exceptions -fno-rtti -DJPEGXL_ENABLE_TRANSCODE_JPEG=0 -DJXL_ENABLE_ASSERT=0 -DJXL_ENABLE_CHECK=0 -DJXL_INTERNAL_LIBRARY_BUILD -DHWY_COMPILE_ONLY_STATIC -I$O/inc -I$J -I$J/lib/include -I$H -I$B/c/include" "$J/lib/$f" "jxl_$(echo ${f%.cc} | tr / _)"; done
for f in aligned_allocator targets per_target; do add "em++ $FL -fno-exceptions -I$H" "$H/hwy/$f.cc" "hwy_$f"; done
for f in "$B"/c/common/*.c "$B"/c/dec/*.c; do add "emcc $FL -I$B/c/include" "$f" "br_$(basename "$(dirname "$f")")_$(basename "${f%.c}")"; done
for f in $(cd "$R" && ls src/*/*.cpp src/*.cpp | grep -v '_ph\.cpp\|_glue\.cpp\|c_api'); do add "em++ $FL -fexceptions -w -DUSE_ZLIB -DUSE_JPEG -DNO_LCMS -DNO_JASPER -DLIBRAW_NOTHREADS -DLIBRAW_NO_WINSOCK2 -DUSE_X3FTOOLS -I$R -I$T -I$W/bjpg -I$Z/include" "$R/$f" "lr_$(echo ${f%.cpp} | tr / _)"; done
xargs -a "$list" -d '\n' -P 16 -n 1 bash -c 'IFS="|" read -r c s o <<< "$0"; [ -s "$o" ] && [ "$o" -nt "$s" ] || { $c -c "$s" -o "$o" || { echo "FAILED $s" >&2; exit 255; }; }'
emar rcs "$O/libraws.a.new" $(cut -d'|' -f3 "$list"); mv "$O/libraws.a.new" "$O/libraws.a"; ls -la "$O/libraws.a"
