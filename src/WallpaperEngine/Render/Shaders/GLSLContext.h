#pragma once

#include <optional>

#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

namespace WallpaperEngine::Render::Shaders {
class GLSLContext {
public:
    /**
     * Types of shaders
     */
    enum UnitType { UnitType_Vertex = 0, UnitType_Fragment = 1 };

    GLSLContext ();
    ~GLSLContext ();

    [[nodiscard]] std::pair<std::string, std::string> toGlsl (const std::string& vertex, const std::string& fragment);

    [[nodiscard]] static GLSLContext& get ();

    /** WPE_SHADER_DUMP=<dir>: write a rejected shader's source there (no-op when unset) */
    static void dumpFailedShader (const char* stage, const std::string& source);

    /**
     * Transparent overlay: layer blend modes (Overlay, Screen... in WE's genericimage shaders) blend against
     * the scene behind, which the overlay does not have. With a backdrop set they blend against that grey
     * instead and write premultiplied colour plus the layer's coverage, so the compositor's result over a
     * video of that brightness is WE's exactly (and close for one near it)
     */
    void setOverlayBackdrop (float luma) { this->m_overlayBackdrop = luma; }

private:
    std::optional<float> m_overlayBackdrop;
    static std::unique_ptr<GLSLContext> sInstance;
};
} // namespace WallpaperEngine::Render::Shaders