#pragma once

#include "steamgriddb/SteamGridDbManager.hpp"

#include <string>

namespace steamgriddb::compose {

struct Params {
    std::string basePath;
    std::string logoPath;
    bool logoEnabled = false;
    float logoScale = 0.28f; // logo height / output height
    float logoFocusX = 0.5f;
    float logoFocusY = 0.5f;
    SteamGridDbManager::HeroPresentation presentation{};
    int cols = 1;
    int rows = 1;
};

/// Bake the base image (crop/zoom from presentation) + optional logo overlay
/// into one PNG at the HOME tile face aspect ratio. Returns false on failure.
bool bakeToPng(const Params& params, const std::string& outPath);

} // namespace steamgriddb::compose
