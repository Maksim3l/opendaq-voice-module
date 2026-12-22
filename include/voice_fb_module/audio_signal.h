#pragma once
#include <voice_fb_module/common.h>
#include <opendaq/data_descriptor_ptr.h>
#include <opendaq/data_packet_ptr.h>
#include <stdexcept>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

/// The block before has nothing to give yet, which is not a mistake in the signal.
struct NoSignalYet : std::runtime_error
{
    NoSignalYet() : std::runtime_error("Waiting for sound from the block before") {}
};

/// Samples of a packet as Float32. Whole numbers, such as those of the WAV Reader, become -1 to 1.
class AudioSamples
{
public:
    const float* read(const DataPacketPtr& packet);

private:
    std::vector<float> converted;
};

/// Sample rate of a mono Float32, Int16 or Int32 signal. Throws std::runtime_error with the reason when the
/// signal is something else, NoSignalYet when there is none.
unsigned readAudioSampleRate(const DataDescriptorPtr& value, const DataDescriptorPtr& domain);

END_NAMESPACE_VOICE_FB_MODULE
