#include "bsml/BSML/SharedCoroutineStarter.hpp"
#include "Utils.hpp"
#include "FPSCounter.hpp"
#include "logging.hpp"
#include <string_view>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include "beatsaber-hook/api.hpp"
#include "System/IntPtr.hpp"
#include "UnityEngine/Bindings/ManagedSpanWrapper.hpp"

#include "UnityEngine/Application.hpp"
#include "UnityEngine/AssetBundleCreateRequest.hpp"
#include "UnityEngine/AssetBundleRequest.hpp"
#include "Effective.hpp"

#include "assets.hpp"

namespace GraphicsTweaks
{
    #define coro(...) custom_types::Helpers::CoroutineHelper::New(__VA_ARGS__)

    safe_ptr<UnityEngine::GameObject*> FPSCounter::counter;

    namespace { bool loadingCounter = false; }

    void FPSCounter::UpdateCounter()
    {
        bool enabled = Effective::FpsCounterAdvanced() && !IsInRender();
        if (counter) counter->SetActive(enabled);
        else if (enabled && !loadingCounter && BSML::SharedCoroutineStarter::get_instance()) {
            loadingCounter = true;
            BSML::SharedCoroutineStarter::StartCoroutine(LoadBund());
        }
    }

    custom_types::Helpers::Coroutine FPSCounter::LoadBund()
    {
        struct Reset { ~Reset() { loadingCounter = false; } } reset;
        safe_ptr<UnityEngine::AssetBundle*> ass;
        co_yield coro(FPSCounter::LoadBundleFromMemoryAsync(Assets::fpscounter_bund, "fpscounter", ass));
        if (!ass)
        {
            ERROR("Could not load the embedded FPS bundle.");
            co_return;
        }

        safe_ptr<UnityEngine::GameObject*> data;
        co_yield coro(FPSCounter::LoadAssetFromBundleAsync(ass.ptr(), "Assets/[Graphy] VR.prefab", i2c::cs_type_of<UnityEngine::GameObject*>(), data));
        if (!data)
        {
            ass->Unload(false);
            ERROR("Couldn't load asset...");
            co_return;
        }
        ass->Unload(false);

        // Keep Graphy inactive until the instance is owned and its requested
        // visibility is known. The rebuilt bundle contains current font assets.
        data->SetActive(false);
        auto counterObj = UnityEngine::GameObject::Instantiate(data.ptr());
        UnityEngine::GameObject::DontDestroyOnLoad(counterObj);
        counter = counterObj;

        UpdateCounter();
        co_return;
    }

    custom_types::Helpers::Coroutine FPSCounter::LoadBundleFromMemoryAsync(std::span<const uint8_t> bytes, std::string_view assetName, safe_ptr<UnityEngine::AssetBundle*>& out)
    {
        out = nullptr;
        if (bytes.empty() || bytes.size() > std::numeric_limits<int32_t>::max()) {
            ERROR("Invalid embedded FPS bundle size.");
            co_return;
        }

        using UnityEngine::Bindings::ManagedSpanWrapper;
        static auto loadFromMemory = i2c::resolve_icall<System::IntPtr, ManagedSpanWrapper*, uint32_t>(
            "UnityEngine.AssetBundle::LoadFromMemoryAsync_Internal_Injected");
        struct TemporaryBundle {
            std::string path;
            ~TemporaryBundle() { if (!path.empty()) unlink(path.c_str()); }
        } temporary;

        UnityEngine::AssetBundleCreateRequest* request = nullptr;
        if (loadFromMemory) {
            // Unity 6's injected binding takes a span and returns a native request pointer.
            ManagedSpanWrapper span{const_cast<uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size())};
            auto nativeRequest = (*loadFromMemory)(&span, 0);
            if (nativeRequest.m_value)
                request = UnityEngine::AssetBundleCreateRequest::BindingsMarshaller::ConvertToManaged(nativeRequest);
        } else {
            // Stock Quest Unity retains the file loader but can strip the memory binding.
            auto cache = UnityEngine::Application::get_temporaryCachePath();
            if (!cache || cache.empty()) {
                ERROR("No temporary cache directory for the embedded bundle.");
                co_return;
            }

            // Keep the published file for the lifetime of the asset bundle: Unity can read it lazily.
            const auto name = assetName.substr(assetName.find_last_of('/') + 1);
            const auto bundlePath = static_cast<std::string>(cache) + "/graphicstweaks-" + std::string(name) + ".bundle";
            auto path = bundlePath + "-XXXXXX";
            int fd = mkstemp(path.data());
            if (fd < 0) {
                ERROR("Could not create a temporary bundle file.");
                co_return;
            }
            temporary.path = std::move(path);
            auto* file = fdopen(fd, "wb");
            if (!file) {
                close(fd);
                ERROR("Could not open the temporary bundle file.");
                co_return;
            }
            const auto written = std::fwrite(bytes.data(), 1, bytes.size(), file);
            const auto closeResult = std::fclose(file);
            if (written != bytes.size() || closeResult != 0) {
                ERROR("Could not write the embedded bundle to the temporary cache.");
                co_return;
            }
            if (std::rename(temporary.path.c_str(), bundlePath.c_str()) != 0) {
                ERROR("Could not publish the embedded bundle to the temporary cache.");
                co_return;
            }
            temporary.path.clear();
            request = UnityEngine::AssetBundle::LoadFromFileAsync(bundlePath);
        }

        if (!request) {
            ERROR("Could not create the embedded bundle load request.");
            co_return;
        }
        safe_ptr<UnityEngine::AssetBundleCreateRequest*> req(request);
        while (!req->get_isDone())
            co_yield nullptr;

        out = req->get_assetBundle();
        co_return;
    }

    custom_types::Helpers::Coroutine FPSCounter::LoadAssetFromBundleAsync(UnityEngine::AssetBundle* bundle, std::string_view name, System::Type* type, safe_ptr<UnityEngine::GameObject*>& out)
    {
        safe_ptr<UnityEngine::AssetBundleRequest*> req(bundle->LoadAssetAsync(name, type));
        if (!req) co_return;
        req->set_allowSceneActivation(true);
        while (!req->get_isDone())
            co_yield nullptr;

        auto asset = req->get_asset();
        if (asset) out = asset.try_cast<UnityEngine::GameObject>().ptr();

        co_return;
    }
}
