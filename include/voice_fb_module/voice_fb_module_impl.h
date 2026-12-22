#pragma once
#include <voice_fb_module/common.h>
#include <voice_fb_module/audio_io.h>
#include <opendaq/module_impl.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

class VoiceFbModule final : public Module
{
public:
    explicit VoiceFbModule(ContextPtr ctx);

    DictPtr<IString, IFunctionBlockType> onGetAvailableFunctionBlockTypes() override;
    FunctionBlockPtr onCreateFunctionBlock(const StringPtr& id,
                                           const ComponentPtr& parent,
                                           const StringPtr& localId,
                                           const PropertyObjectPtr& config) override;

private:
    std::shared_ptr<AudioContext> audioContext;
};

END_NAMESPACE_VOICE_FB_MODULE
