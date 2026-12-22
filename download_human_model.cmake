# Downloads the human voice model of the AI Voice block, about 2.3 GB. Files that are already there are kept.
# X-VC (MIT, github.com/Jerrister/X-VC), exported and trained further by the FluffyVoices project.
set(BASE https://huggingface.co/JohnBlvck/FluffyVoices/resolve/5a88e1c317324f2cf34bfc047e17ef06350eef80)
set(FILES
  semantic_tokenizer_480.onnx 7825bbdb8bb05c3aeee0b48f14c6e05047d019db5d84692e2983920fd527ae06
  converter_480.onnx 636a95d653b4b75a2007efc03f753cf7cb278364fc6e1442d5b076065dd14d3e
  sac_decoder.onnx b66fe38f4298fd762b0414d513968d3cc97e55f4b2916db84e669c2e43563b9e
  sac_encoder.onnx 06ddc98b9d43b294b27b4ccfc43072257531c36d03f275e7103099cb563cedf5
  speaker_encoder.onnx 13a1b5f83617b8ade46445317b4ad90e5a9f3c4238b1689b6c4a3c60444e6d34
  assets/frame_mel_fb.bin cbd9739c11ffb68ca800cc11a6bb67f094b7cc8be58a67e9269f79fc1928eecf
  assets/hann400.bin 9336ce3c7c7a0263b32d468d98fcff67cfd06621c3e10a515875746caf4cdfc4
  assets/hann640.bin 1d84c839540e5fa6cd187094dee8c0830d519a649261c058ab2400f16aa9844d
  assets/kaldi_mel_fb.bin 3f81383268b74c791df9b1e0fdaa54357ea867fe02a75710cf53edbef3f6432c
  assets/povey400.bin a396b90a8784f0dc7048fb8c84ef2c547a1080ae5429e0042489972f7307a20a
  assets/whisper_mel_fb.bin 7b5d7251fbad8a593a6564d92c6069e282812404adfcf8505161108c4aa159d8
)
while (FILES)
  list(POP_FRONT FILES name hash)
  message(STATUS "Human voice model: ${name}")
  file(DOWNLOAD ${BASE}/${name} ${FOLDER}/${name} EXPECTED_HASH SHA256=${hash} SHOW_PROGRESS)
endwhile()
