#pragma once
#include <voice_fb_module/common.h>
#include <string>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Reads a whole recording as mono at the given rate. WAV, MP3 and FLAC work everywhere,
// on Windows also what the system can decode, such as the M4A files of Sound Recorder.
// Throws with the reason when the file cannot be used. The path is UTF-8.
std::vector<float> readAudioFile(const std::string& path, unsigned sampleRate);

END_NAMESPACE_VOICE_FB_MODULE
