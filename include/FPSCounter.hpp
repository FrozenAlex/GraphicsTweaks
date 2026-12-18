#pragma once
#include <span>
#include "beatsaber-hook/safeptr.hpp"

#include "custom-types/coroutine.hpp"

#include "UnityEngine/AssetBundle.hpp"
#include "UnityEngine/GameObject.hpp"

namespace GraphicsTweaks
{
    class FPSCounter
    {
    public:
        static safe_ptr<UnityEngine::GameObject*> counter;

        static void UpdateCounter();

        static custom_types::Helpers::Coroutine LoadBund();

        static custom_types::Helpers::Coroutine LoadBundleFromMemoryAsync(std::span<const uint8_t> bytes, std::string_view assetName, safe_ptr<UnityEngine::AssetBundle*>& out);

        static custom_types::Helpers::Coroutine LoadAssetFromBundleAsync(UnityEngine::AssetBundle* bundle, std::string_view name, System::Type* type, safe_ptr<UnityEngine::GameObject*>& out);
    };
};
