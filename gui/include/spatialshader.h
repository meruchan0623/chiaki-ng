#pragma once

#include <regex>
#include <string>

inline std::string spatialShaderWithConstantOffsets(const std::string &source)
{
    // Keep each convolution tap and its weight. Use the texture unit's
    // integer offset for intermediate textures in the FSRCNNX network.
    static const std::regex tap(R"(((?:FEATURE|MODEL|RES)[0-9]+)_texOff\(vec2\((-?[0-2]),\s*(-?[0-2])\)\))");
    return std::regex_replace(source, tap,
        "($1_mul * vec4(textureLodOffset($1_raw, $1_pos, 0.0, ivec2($2, $3))))");
}
