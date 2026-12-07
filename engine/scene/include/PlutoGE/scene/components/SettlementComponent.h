#pragma once

#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/procedural/SettlementLayout.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace PlutoGE::scene
{
    class FoliageComponent;
    class Scene;

    // A town or city laid out around its entity (docs/SETTLEMENTS.md): streets, blocks, squares and parks from a few
    // settings (procedural::SettlementSettings), and buildings placed as instances of the Foliage component beside it,
    // one foliage type per building model. Terrain biomes read the layout through the Settlement rule input (paint the
    // streets, keep trees out of town), and the overview bake paints its roofs, so near and far agree.
    //
    // The layout is generated, never saved: the same settings, position and ground give the same town on every load.
    // The entity's name names the settlement for rules that read only one ("Lyon:Streets").
    class SettlementComponent : public TypedComponent<SettlementComponent>
    {
    public:
        SettlementComponent() = default;

        void Update(float deltaTime) override;
        bool RequiresFrameUpdate() const override { return m_generateOnLoad && !m_generated; }
        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        const procedural::SettlementSettings &GetSettings() const { return m_settings; }
        // New settings take effect at the next Generate (and the next layout a terrain reads).
        void SetSettings(procedural::SettlementSettings settings);
        bool GetGenerateOnLoad() const { return m_generateOnLoad; }
        void SetGenerateOnLoad(bool generate) { m_generateOnLoad = generate; }

        // The layout for the current settings, position and ground: built when one of them changed since the last
        // call (reading the ground from the scene's terrain world files), else the one already built. Safe to call
        // from any thread; the layout itself is immutable.
        [[nodiscard]] std::shared_ptr<const procedural::SettlementLayout> GetLayout() const;

        struct GenerateResult
        {
            std::size_t buildings = 0;
            std::vector<std::string> warnings;
        };
        // Places the layout's buildings in the Foliage component beside it (replacing the ones it placed before; hand
        // placed instances stay), and when the layout changed after terrain tiles had read it, asks the scene's terrain
        // worlds to repaint their loaded tiles.
        GenerateResult Generate();
        bool HasGenerated() const { return m_generated; }
        // Whether the placed buildings come from the current settings and position (Generate again when not).
        [[nodiscard]] bool IsUpToDate() const { return m_generated && m_appliedSignature == Signature(); }
        // The layout built last, without building one (null before the first): for showing its numbers.
        [[nodiscard]] std::shared_ptr<const procedural::SettlementLayout> GetBuiltLayout() const
        {
            std::lock_guard lock(m_layoutMutex);
            return m_layout;
        }
        const std::vector<std::string> &GetLastWarnings() const { return m_lastWarnings; }
        FoliageComponent *GetFoliage() const;

        // Every active settlement in a scene, for the Settlement rule input; null when there are none.
        [[nodiscard]] static std::shared_ptr<const procedural::SettlementSet> Collect(const Scene &scene);

    private:
        [[nodiscard]] std::uint64_t Signature() const;
        [[nodiscard]] procedural::SettlementGround MakeGround(glm::vec2 centre, std::vector<std::string> &warnings) const;

        procedural::SettlementSettings m_settings;
        bool m_generateOnLoad = true;
        bool m_generated = false;
        std::vector<std::string> m_lastWarnings;

        mutable std::mutex m_layoutMutex;
        mutable std::shared_ptr<const procedural::SettlementLayout> m_layout;
        mutable std::uint64_t m_layoutSignature = 0;
        mutable std::vector<std::string> m_layoutWarnings;
        mutable std::uint32_t m_layoutBuilds = 0;   // how many layouts were built (the first needs no tile refresh)
        std::uint64_t m_appliedSignature = 0;       // the layout whose buildings are in the foliage
    };
}
