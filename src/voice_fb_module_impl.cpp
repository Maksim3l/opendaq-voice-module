#include <voice_fb_module/voice_fb_module_impl.h>
#include <voice_fb_module/ai_voice_fb_impl.h>
#include <voice_fb_module/effect_fb_impl.h>
#include <voice_fb_module/file_input_fb_impl.h>
#include <voice_fb_module/mic_input_fb_impl.h>
#include <voice_fb_module/speaker_output_fb_impl.h>
#include <voice_fb_module/version.h>
#include <coretypes/version_info_factory.h>
#include <opendaq/custom_log.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

VoiceFbModule::VoiceFbModule(ContextPtr ctx)
    : Module("VoiceFunctionBlockModule",
             VersionInfo(VOICE_FB_MODULE_MAJOR_VERSION, VOICE_FB_MODULE_MINOR_VERSION, VOICE_FB_MODULE_PATCH_VERSION),
             std::move(ctx),
             "VoiceFunctionBlockModule")
    , audioContext(std::make_shared<AudioContext>())
{
}

DictPtr<IString, IFunctionBlockType> VoiceFbModule::onGetAvailableFunctionBlockTypes()
{
    auto types = Dict<IString, IFunctionBlockType>();
    for (const auto& type : {MicInputFbImpl::CreateType(), FileInputFbImpl::CreateType(), SpeakerOutputFbImpl::CreateType(), AiVoiceFbImpl::CreateType()})
        types.set(type.getId(), type);
    for (const auto& definition : effectDefinitions())
        types.set(definition.id, EffectFbImpl::CreateType(definition));
    return types;
}

FunctionBlockPtr VoiceFbModule::onCreateFunctionBlock(const StringPtr& id,
                                                      const ComponentPtr& parent,
                                                      const StringPtr& localId,
                                                      const PropertyObjectPtr& /*config*/)
{
    if (id == MicInputFbImpl::CreateType().getId())
        return createWithImplementation<IFunctionBlock, MicInputFbImpl>(audioContext, context, parent, localId);
    if (id == FileInputFbImpl::CreateType().getId())
        return createWithImplementation<IFunctionBlock, FileInputFbImpl>(context, parent, localId);
    if (id == AiVoiceFbImpl::CreateType().getId())
        return createWithImplementation<IFunctionBlock, AiVoiceFbImpl>(context, parent, localId);
    if (id == SpeakerOutputFbImpl::CreateType().getId())
        return createWithImplementation<IFunctionBlock, SpeakerOutputFbImpl>(audioContext, context, parent, localId);

    for (const auto& definition : effectDefinitions())
        if (id == definition.id)
            return createWithImplementation<IFunctionBlock, EffectFbImpl>(definition, context, parent, localId);

    LOG_W("Function block \"{}\" not found", id);
    DAQ_THROW_EXCEPTION(NotFoundException, "Function block not found");
}

END_NAMESPACE_VOICE_FB_MODULE
