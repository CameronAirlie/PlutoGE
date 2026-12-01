#pragma once

// Property text for the fog components (HeightFogComponent, FogVolumeComponent). Malformed or non-finite text keeps the
// current value rather than throwing out of scene loading; the components clamp what remains.
#include <glm/glm.hpp>

#include <cmath>
#include <cstdio>
#include <string>

namespace PlutoGE::scene::fog_text
{
    inline float Float(const std::string &text, float fallback)
    {
        try
        {
            const float value = std::stof(text);
            return std::isfinite(value) ? value : fallback;
        }
        catch (const std::exception &)
        {
            return fallback;
        }
    }

    inline int Int(const std::string &text, int fallback)
    {
        try
        {
            return std::stoi(text);
        }
        catch (const std::exception &)
        {
            return fallback;
        }
    }

    inline bool Bool(const std::string &text) { return text == "true" || text == "True" || text == "1"; }

    template <int N>
    glm::vec<N, float> Vector(const std::string &text, glm::vec<N, float> fallback)
    {
        float values[4]{};
        const int read = std::sscanf(text.c_str(), "%f,%f,%f,%f", &values[0], &values[1], &values[2], &values[3]);
        if (read < N)
            return fallback;
        glm::vec<N, float> result;
        for (int index = 0; index < N; ++index)
        {
            if (!std::isfinite(values[index]))
                return fallback;
            result[index] = values[index];
        }
        return result;
    }

    inline std::string Text(float value) { return std::to_string(value); }
    inline std::string Text(glm::vec2 value) { return Text(value.x) + "," + Text(value.y); }
    inline std::string Text(glm::vec3 value) { return Text(value.x) + "," + Text(value.y) + "," + Text(value.z); }
    // Color properties are RGBA (the property editor's ColorEdit4); fog colours are opaque.
    inline std::string ColorText(glm::vec3 value) { return Text(value) + ",1.000000"; }
}
