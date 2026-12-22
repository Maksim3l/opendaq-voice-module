#include "onnx_runtime.h"
#include <stdexcept>
#include <string>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

BEGIN_NAMESPACE_VOICE_FB_MODULE

std::filesystem::path moduleFolder()
{
#ifdef _WIN32
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&moduleFolder), &module);
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
    return std::filesystem::path(path).parent_path();
#else
    Dl_info info{};
    dladdr(reinterpret_cast<void*>(&moduleFolder), &info);
    return std::filesystem::path(info.dli_fname ? info.dli_fname : "").parent_path();
#endif
}

// Loaded by its full path on first use. Windows has an older onnxruntime.dll of its own that must not be picked up,
// and without the runtime the other voice blocks still have to work.
void loadRuntime()
{
    static const bool loaded = []
    {
        using GetApiBase = const OrtApiBase*(ORT_API_CALL*)();
#ifdef _WIN32
        const HMODULE library = LoadLibraryW((moduleFolder() / "onnxruntime.dll").c_str());
        const auto getApiBase = library ? reinterpret_cast<GetApiBase>(GetProcAddress(library, "OrtGetApiBase")) : nullptr;
#else
        void* library = dlopen((moduleFolder() / "libonnxruntime.so").c_str(), RTLD_NOW);
        const auto getApiBase = library ? reinterpret_cast<GetApiBase>(dlsym(library, "OrtGetApiBase")) : nullptr;
#endif
        const OrtApi* api = getApiBase ? getApiBase()->GetApi(ORT_API_VERSION) : nullptr;
        if (api)
            Ort::InitApi(api);
        return api != nullptr;
    }();
    if (!loaded)
        throw std::runtime_error("ONNX Runtime is missing beside the voice module");
}

END_NAMESPACE_VOICE_FB_MODULE
