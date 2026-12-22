#pragma once
#include <voice_fb_module/common.h>
#include <opendaq/data_descriptor_ptr.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

/// Sample rate of a mono Float32 signal. Throws std::runtime_error with the reason when the
/// signal is something else.
unsigned readAudioSampleRate(const DataDescriptorPtr& value, const DataDescriptorPtr& domain);

END_NAMESPACE_VOICE_FB_MODULE
