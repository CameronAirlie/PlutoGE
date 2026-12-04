// Per-emitter Doppler scale and teleport handling, checked through the velocities the OpenAL backend gives its sources
// (OpenAL's Doppler factor is global, so an emitter's own strength is its velocity relative to the listener, scaled).
#include "PlutoGE/audio/AudioSystem.h"
#include <AL/al.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
    void Check(bool value, const std::string &message)
    {
        if (!value) throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 0.5f) { return std::abs(a - b) <= tolerance; }

    // The velocity OpenAL holds for the source placed at `position`.
    glm::vec3 SourceVelocityAt(const glm::vec3 &position)
    {
        for (ALuint source = 1; source < 4096; ++source)
        {
            if (!alIsSource(source)) continue;
            ALfloat p[3]{};
            alGetSource3f(source, AL_POSITION, &p[0], &p[1], &p[2]);
            if (Near(p[0], position.x, 0.01f) && Near(p[1], position.y, 0.01f) && Near(p[2], position.z, 0.01f))
            {
                ALfloat v[3]{};
                alGetSource3f(source, AL_VELOCITY, &v[0], &v[1], &v[2]);
                return {v[0], v[1], v[2]};
            }
        }
        throw std::runtime_error("No source at the emitter's position");
    }
}

int main() try
{
    using namespace PlutoGE::audio;
    const auto path = std::filesystem::temp_directory_path() /
        ("PlutoGE-audio-doppler-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    struct Remove { std::filesystem::path path; ~Remove() { std::error_code error; std::filesystem::remove(path, error); } } cleanup{path};
    {
        std::ofstream file(path, std::ios::binary);
        const auto write = [&](std::uint32_t value, int bytes) { for (int i = 0; i < bytes; ++i) file.put(static_cast<char>((value >> (i * 8)) & 255)); };
        file.write("RIFF", 4); write(36 + 96000, 4); file.write("WAVEfmt ", 8);
        write(16, 4); write(1, 2); write(1, 2); write(48000, 4); write(96000, 4); write(2, 2); write(16, 2);
        file.write("data", 4); write(96000, 4); for (int i = 0; i < 48000; ++i) write(0, 2);
    }
    AudioSystem audio;
    Check(audio.Initialize(), "Null audio device initialization failed");
    struct Shutdown { AudioSystem &audio; ~Shutdown() { audio.Shutdown(); } } shutdown{audio};
    Check(audio.PreloadClip(path.string()), "Clip preparation failed");

    // Longer than the audio system's parameter interval (1/30 s), so every update repositions the source.
    constexpr float dt = 0.04f;
    ListenerState listener;
    listener.active = true;
    EmitterState jet;
    jet.key = 1;
    jet.clipPath = path.string();
    jet.playing = jet.looping = jet.spatialized = true;
    jet.minDistance = 10.0f;
    jet.maxDistance = 5000.0f;
    jet.dopplerScale = 4.0f;
    const auto step = [&](glm::vec3 listenerMove, glm::vec3 jetMove) {
        listener.position += listenerMove * dt;
        jet.position += jetMove * dt;
        audio.Update(listener, {jet}, dt);
    };

    // Chase view: the listener flies with the jet at 200 m/s. Nothing moves relative to it, so no shift, whatever the scale.
    jet.position = {0.0f, 0.0f, -20.0f};
    audio.Update(listener, {jet}, dt);
    step({200.0f, 0.0f, 0.0f}, {200.0f, 0.0f, 0.0f});
    step({200.0f, 0.0f, 0.0f}, {200.0f, 0.0f, 0.0f});
    const auto together = SourceVelocityAt(jet.position);
    Check(Near(together.x, 200.0f) && Near(together.y, 0.0f) && Near(together.z, 0.0f),
          "A sound moving with the listener gets the listener's velocity (no relative motion); got " +
              std::to_string(together.x) + "," + std::to_string(together.y) + "," + std::to_string(together.z));

    // Flyby: the listener stops; the jet passes at 200 m/s and its relative velocity is scaled by 4.
    step({0.0f, 0.0f, 0.0f}, {200.0f, 0.0f, 0.0f});
    step({0.0f, 0.0f, 0.0f}, {200.0f, 0.0f, 0.0f});
    const auto passing = SourceVelocityAt(jet.position);
    Check(Near(passing.x, 800.0f), "A passing sound's velocity relative to a still listener is scaled (got " +
                                       std::to_string(passing.x) + ")");

    // Teleport: the jet jumps 4 km in one frame (a respawn). That is not motion and must not sweep the pitch.
    step({0.0f, 0.0f, 0.0f}, {100000.0f, 0.0f, 0.0f});
    const auto jumped = SourceVelocityAt(jet.position);
    Check(Near(jumped.x, 0.0f), "A teleport has no Doppler velocity (got " + std::to_string(jumped.x) + ")");

    // The default scale keeps the motion as it is.
    jet.dopplerScale = 1.0f;
    step({0.0f, 0.0f, 0.0f}, {-150.0f, 0.0f, 0.0f});
    step({0.0f, 0.0f, 0.0f}, {-150.0f, 0.0f, 0.0f});
    Check(Near(SourceVelocityAt(jet.position).x, -150.0f), "Scale 1 passes the emitter's velocity through");
    // Short frames (100 fps): a fast mover is still placed every frame, so its pitch and gain never step at the 30 Hz
    // parameter cadence. SourceVelocityAt throws when no source sits at the emitter's new position.
    for (int frame = 0; frame < 5; ++frame)
    {
        jet.position += glm::vec3(-150.0f, 0.0f, 0.0f) * 0.01f;
        audio.Update(listener, {jet}, 0.01f);
        Check(Near(SourceVelocityAt(jet.position).x, -150.0f), "A fast mover is placed every frame");
    }
    Check(alGetError() == AL_NO_ERROR, "OpenAL error");
    std::cout << "PASS: Doppler scale is relative to the listener, scales passing sounds, ignores teleports, defaults to 1, places fast movers every frame\n";
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << "FAILED: " << error.what() << '\n';
    return 1;
}
