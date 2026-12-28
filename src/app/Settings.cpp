#include "app/Settings.hpp"

#include "app/util/Files.hpp"
#include "core/json/Json.hpp"

#include <algorithm>

namespace sloptube::app {

Settings Settings::load(const std::filesystem::path& file) {
    Settings settings;
    auto text = readText(file);
    if (!text) {
        return settings;
    }
    auto root = json::parse(*text);
    if (!root) {
        return settings;
    }
    // Absent keys keep their defaults, so settings added later need no migration.
    const auto read = [&](std::string_view pointer, bool& value) {
        if (json::has(*root, pointer)) {
            value = json::boolean(*root, pointer);
        }
    };
    read("/backgroundPlay", settings.backgroundPlay);
    read("/pictureInPicture", settings.pictureInPicture);
    read("/autoplay", settings.autoplay);
    read("/stableVolume", settings.stableVolume);
    read("/ambientMode", settings.ambientMode);
    read("/uploadNotifications", settings.uploadNotifications);
    read("/checkUpdates", settings.checkUpdates);
    read("/hideCreateButton", settings.hideCreateButton);
    settings.interfaceSize = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/interfaceSize"), 0, kInterfaceSizes - 1));
    settings.language = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/language"), 0, kLanguageChoices - 1));
    settings.appearance = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/appearance"), 0, kAppearanceChoices - 1));
    settings.accent = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/accent"), 0, kAccentChoices - 1));
    if (json::has(*root, "/accentHex")) {
        settings.accentHex = std::string(json::string(*root, "/accentHex"));
    }
    settings.thumbAmbient = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/thumbAmbient"), 0, kThumbAmbientChoices - 1));
    if (json::has(*root, "/thumbAmbientHex")) {
        settings.thumbAmbientHex = std::string(json::string(*root, "/thumbAmbientHex"));
    }
    settings.fontFamily = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/fontFamily"), 0, kFontChoices - 1));
    settings.miniPlayerStyle = static_cast<int>(
        std::clamp<std::int64_t>(json::integer(*root, "/miniPlayerStyle"), 0, kMiniPlayerStyles - 1));
    if (json::has(*root, "/seekStepSeconds")) {
        const int loadedStep = static_cast<int>(json::integer(*root, "/seekStepSeconds"));
        for (const int allowed : kSeekSteps) {
            if (loadedStep == allowed) {
                settings.seekStepSeconds = loadedStep;
                break;
            }
        }
    }
    if (json::has(*root, "/region")) {
        settings.region = std::string(json::string(*root, "/region"));
    }
    return settings;
}

void Settings::save(const std::filesystem::path& file) const {
    json::Writer out;
    out.beginObject()
        .field("backgroundPlay", backgroundPlay)
        .field("pictureInPicture", pictureInPicture)
        .field("autoplay", autoplay)
        .field("stableVolume", stableVolume)
        .field("ambientMode", ambientMode)
        .field("uploadNotifications", uploadNotifications)
        .field("checkUpdates", checkUpdates)
        .field("interfaceSize", static_cast<std::int64_t>(interfaceSize))
        .field("language", static_cast<std::int64_t>(language))
        .field("appearance", static_cast<std::int64_t>(appearance))
        .field("accent", static_cast<std::int64_t>(accent))
        .field("accentHex", accentHex)
        .field("thumbAmbient", static_cast<std::int64_t>(thumbAmbient))
        .field("thumbAmbientHex", thumbAmbientHex)
        .field("fontFamily", static_cast<std::int64_t>(fontFamily))
        .field("hideCreateButton", hideCreateButton)
        .field("miniPlayerStyle", static_cast<std::int64_t>(miniPlayerStyle))
        .field("seekStepSeconds", static_cast<std::int64_t>(seekStepSeconds))
        .field("region", region)
        .endObject();
    writeText(file, out.take());
}

} // namespace sloptube::app
