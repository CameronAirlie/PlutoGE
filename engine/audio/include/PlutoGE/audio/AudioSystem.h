#pragma once

#include <cstdint>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

namespace PlutoGE::audio
{
    struct ListenerState
    {
        bool active = false;
        glm::vec3 position{0.0f};
        glm::vec3 forward{0.0f, 0.0f, -1.0f};
        glm::vec3 up{0.0f, 1.0f, 0.0f};
        float masterVolume = 1.0f;
        float occlusionStrength = 1.0f;
        float airAbsorptionStrength = 1.0f;
        float lowPassStrength = 0.0f;
        float environmentReverbWet = 0.0f;
        float environmentReverbDecay = 1.0f;
        float environmentReverbDensity = 1.0f;
        float environmentReverbDiffusion = 1.0f;
        float environmentEchoWet = 0.0f;
        float environmentEchoDelay = 0.15f;
        float environmentEchoFeedback = 0.25f;
        float environmentLowPass = 0.0f;
        float environmentGain = 1.0f;
    };

    struct EmitterState
    {
        std::uint64_t key = 0;
        std::string clipPath;
        glm::vec3 position{0.0f};
        bool playing = false;
        bool paused = false;
        bool looping = false;
        bool spatialized = true;
        bool restartRequested = false;
        float volume = 1.0f;
        float pitch = 1.0f;
        float minDistance = 1.0f;
        float maxDistance = 25.0f;
        float rolloff = 1.0f;
        float occlusion = 0.0f;
        float airAbsorptionStrength = 1.0f;
        float lowPassStrength = 0.0f;
        // Multiplies the Doppler shift from this emitter's motion relative to the listener (1 = the engine's).
        float dopplerScale = 1.0f;
    };

    class AudioSystem
    {
    public:
        static constexpr std::size_t MaximumMixedVoiceCount = 64;
        struct AudioClip
        {
            int channels = 0;
            int sampleRate = 0;
            std::vector<float> samples;
            std::vector<float> monoSamples;
            unsigned int backendBuffer = 0;
            unsigned int monoBackendBuffer = 0;
        };

        struct ActiveVoice
        {
            void *sourceVoice = nullptr;
            unsigned int backendSource = 0;
            unsigned int backendFilter = 0;
            std::string clipPath;
            int channels = 0;
            int sampleRate = 0;
            bool paused = false;
            bool looping = false;
            bool spatialized = false;
            bool usingSpatialPlayback = false;
            bool hasPreviousSpatialState = false;
            glm::vec3 previousListenerPosition{0.0f};
            glm::vec3 previousEmitterPosition{0.0f};
            float appliedPitch = -1.0f;
            float appliedGain = -1.0f;
            float appliedFilterDamping = -1.0f;
            bool environmentSendApplied = false;
            float smoothedOcclusion = 0.0f;
            float smoothedAirAbsorption = 0.0f;
            float parameterUpdateAccumulator = 1.0f / 30.0f;
            // Time since the source was last placed: what its last movement took (its velocity's divisor).
            float secondsSinceSpatialUpdate = 0.0f;
            std::vector<float> dspMatrix;
        };

        AudioSystem() = default;
        ~AudioSystem() = default;

        bool Initialize();
        void Shutdown();
        void Update(const ListenerState &listener, const std::vector<EmitterState> &emitters, float deltaTime);
        bool PreloadClip(const std::string &clipPath);
        // Drops a cached clip after its file changed on disk; voices playing it stop and the next play decodes the
        // new file. Returns true when the clip was cached.
        bool ForgetClip(const std::string &clipPath);
        void PrewarmVoicePool(std::size_t voiceCount);
        // Player output volume (0-1), applied at the output stage on top of every listener and emitter gain.
        // It belongs to the application rather than a scene, so it survives scene changes.
        void SetOutputVolume(float volume);
        [[nodiscard]] float GetOutputVolume() const { return m_outputVolume; }
        void ClearEmitters();
        bool IsEmitterActive(std::uint64_t key) const;
        bool IsAvailable() const { return m_initialized; }

    private:
        bool EnsureClipLoaded(const std::string &clipPath, const AudioClip *&clip);
        void DestroyVoice(std::uint64_t key, bool stopPlayback = true);
        void StopInactiveEmitters(const std::vector<std::uint64_t> &activeKeys);
        void UpdateVoice(ActiveVoice &voice, const ListenerState &listener, const EmitterState &emitter, float deltaTime);
        float ComputeAttenuation(const EmitterState &emitter, float distance) const;
        float ComputePan(const ListenerState &listener, const EmitterState &emitter) const;

        bool m_initialized = false;
        float m_outputVolume = 1.0f;
        float m_appliedOutputVolume = -1.0f;
        void *m_xaudio = nullptr;
        void *m_masterVoice = nullptr;
        void *m_openAlDevice = nullptr;
        void *m_openAlContext = nullptr;
        unsigned int m_outputChannels = 2;
        unsigned int m_outputChannelMask = 0;
        bool m_spatialAudioInitialized = false;
        bool m_usingOpenAl = false;
        bool m_openAlEfxAvailable = false;
        unsigned int m_openAlEnvironmentEffect = 0;
        unsigned int m_openAlEnvironmentSlot = 0;
        bool m_hasOpenAlEnvironmentState = false;
        std::array<float, 7> m_openAlEnvironmentState{};
        // The listener's motion this update (both backends): what Doppler and fast-mover placement are relative to.
        bool m_hasPreviousListenerPosition = false;
        glm::vec3 m_previousListenerPosition{0.0f};
        glm::vec3 m_listenerVelocity{0.0f};
        std::array<std::uint8_t, 20> m_spatialAudioHandle{};
        std::unordered_map<std::string, AudioClip> m_clipCache;
        std::unordered_map<std::uint64_t, ActiveVoice> m_activeVoices;
        std::vector<unsigned int> m_availableOpenAlSources;
        std::vector<unsigned int> m_availableOpenAlFilters;
    };
}
