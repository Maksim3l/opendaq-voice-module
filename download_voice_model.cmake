# Downloads the voice model of the AI Voice block, about 570 MB. Files that are already there are kept.
# MeanVC2 is Apache-2.0, the speaker encoder is CC BY-SA 3.0. See NOTICE in the folder.
set(BASE https://huggingface.co/kiarina/MeanVC2-ONNX/resolve/2db97430c6e315a819daa30e255e14615205a3d1)
set(FILES
  fbank.onnx ecbe193170abe98a8c0ba9299e8fe21b418145aca924e351c667b9257c3e28c8
  asr.onnx 27b03b3c64ef89d7d0b60e686b62f84ee5ef4f9ca943d1fab6def306721e33d9
  gtm.onnx f03ff1e9da3c373445f7518fa36fc99980fe4326447235fa89ea1923f57ee224
  dit.onnx 6e56208ad1de532ffac9c0fc622049049908096dabb1b9816e9ded45a505dce3
  vocos.onnx f5f08602215204d1da27df5f74939084f0a9f7709fa1a1c976e330fa0391c95d
  speaker/speaker.int8.onnx ccd31b45eb2162937b94921d6e64fdd2cf5bf77193ad6f738e85f06a914a95ca
)
while (FILES)
  list(POP_FRONT FILES name hash)
  message(STATUS "Voice model: ${name}")
  file(DOWNLOAD ${BASE}/${name} ${FOLDER}/${name} EXPECTED_HASH SHA256=${hash} SHOW_PROGRESS)
endwhile()
file(DOWNLOAD ${BASE}/NOTICE ${FOLDER}/NOTICE)
