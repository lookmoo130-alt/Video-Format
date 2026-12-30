# the parts of OpenH264 that encode
S=$1; echo $S/codec/common/src/*.cpp $S/codec/encoder/core/src/*.cpp $S/codec/encoder/plus/src/welsEncoderExt.cpp $S/codec/processing/src/{adaptivequantization,backgrounddetection,common,complexityanalysis,denoise,downsample,imagerotate,scenechangedetection,scrolldetection,vaacalc}/*.cpp
