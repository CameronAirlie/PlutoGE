#include "PlutoGE/render/LightProfile.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <charconv>

namespace PlutoGE::render
{
    namespace
    {
        void Fail(std::string *error, std::string message)
        {
            if (error) *error = std::move(message);
        }

        bool StartsWithNoCase(std::string_view text, std::string_view prefix)
        {
            if (text.size() < prefix.size()) return false;
            for (std::size_t index = 0; index < prefix.size(); ++index)
                if (std::toupper(static_cast<unsigned char>(text[index])) != std::toupper(static_cast<unsigned char>(prefix[index])))
                    return false;
            return true;
        }

        std::string_view Trim(std::string_view text)
        {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
            return text;
        }

        // The numbers after the TILT line, separated by whitespace or commas (both occur in real files).
        class NumberReader
        {
        public:
            explicit NumberReader(std::string_view text) : m_text(text) {}
            bool Next(float &value)
            {
                while (m_position < m_text.size() &&
                       (std::isspace(static_cast<unsigned char>(m_text[m_position])) || m_text[m_position] == ','))
                    ++m_position;
                if (m_position >= m_text.size()) return false;
                const char *begin = m_text.data() + m_position;
                const char *end = m_text.data() + m_text.size();
                // from_chars rejects a leading '+', which some exporters write.
                if (*begin == '+') ++begin, ++m_position;
                const auto [next, code] = std::from_chars(begin, end, value);
                if (code != std::errc{} || !std::isfinite(value)) return false;
                m_position += static_cast<std::size_t>(next - begin);
                return true;
            }

        private:
            std::string_view m_text;
            std::size_t m_position = 0;
        };

        // Interpolates `values` (one per ascending `angles`) at `angle`; zero outside the measured range.
        float Interpolate(const std::vector<float> &angles, float angle, std::size_t &index, float &blend)
        {
            if (angles.size() == 1)
            {
                index = 0;
                blend = 0.0f;
                return std::abs(angle - angles[0]) <= 1.0e-3f ? 1.0f : 0.0f;
            }
            if (angle < angles.front() - 1.0e-3f || angle > angles.back() + 1.0e-3f)
                return 0.0f;
            const auto upper = std::upper_bound(angles.begin(), angles.end(), angle);
            index = upper == angles.begin() ? 0u : std::min<std::size_t>(std::size_t(upper - angles.begin()) - 1u, angles.size() - 2u);
            const float span = angles[index + 1] - angles[index];
            blend = span > 0.0f ? std::clamp((angle - angles[index]) / span, 0.0f, 1.0f) : 0.0f;
            return 1.0f;
        }
    }

    bool PhotometricProfile::IsValid() const noexcept
    {
        if (verticalAngles.empty() || horizontalAngles.empty() ||
            candela.size() != verticalAngles.size() * horizontalAngles.size())
            return false;
        if (!std::is_sorted(verticalAngles.begin(), verticalAngles.end()) ||
            !std::is_sorted(horizontalAngles.begin(), horizontalAngles.end()))
            return false;
        return verticalAngles.front() >= 0.0f && verticalAngles.back() <= 180.0f && horizontalAngles.front() >= 0.0f &&
               horizontalAngles.back() <= 360.0f && PeakCandela() > 0.0f;
    }

    float PhotometricProfile::PeakCandela() const noexcept
    {
        float peak = 0.0f;
        for (const float value : candela)
            peak = std::max(peak, value);
        return peak;
    }

    float PhotometricProfile::Sample(float verticalDegrees, float horizontalDegrees) const noexcept
    {
        if (verticalAngles.empty() || horizontalAngles.empty()) return 0.0f;
        // Fold the horizontal angle into the range the file covers, by its symmetry.
        float horizontal = std::fmod(horizontalDegrees, 360.0f);
        if (horizontal < 0.0f) horizontal += 360.0f;
        const float first = horizontalAngles.front(), last = horizontalAngles.back();
        if (horizontalAngles.size() == 1 || last <= 0.0f)
            horizontal = first;                                 // the same in every plane
        else if (first >= 90.0f - 1.0e-3f && last <= 270.0f + 1.0e-3f)
        {
            // Bilateral about the 90-270 plane.
            if (horizontal < 90.0f) horizontal = 180.0f - horizontal;
            else if (horizontal > 270.0f) horizontal = 540.0f - horizontal;
        }
        else if (last <= 90.0f + 1.0e-3f)
        {
            if (horizontal > 180.0f) horizontal = 360.0f - horizontal; // quadrants
            if (horizontal > 90.0f) horizontal = 180.0f - horizontal;
        }
        else if (last <= 180.0f + 1.0e-3f && horizontal > 180.0f)
            horizontal = 360.0f - horizontal;                   // bilateral about the 0-180 plane
        std::size_t h = 0, v = 0;
        float hBlend = 0.0f, vBlend = 0.0f;
        if (Interpolate(horizontalAngles, horizontal, h, hBlend) == 0.0f ||
            Interpolate(verticalAngles, std::clamp(verticalDegrees, 0.0f, 180.0f), v, vBlend) == 0.0f)
            return 0.0f;
        const std::size_t columns = verticalAngles.size();
        const auto at = [&](std::size_t row, std::size_t column)
        {
            row = std::min(row, horizontalAngles.size() - 1);
            column = std::min(column, columns - 1);
            return candela[row * columns + column];
        };
        const float lower = at(h, v) + (at(h, v + 1) - at(h, v)) * vBlend;
        const float upper = at(h + 1, v) + (at(h + 1, v + 1) - at(h + 1, v)) * vBlend;
        return std::max(lower + (upper - lower) * hBlend, 0.0f);
    }

    std::optional<PhotometricProfile> ParseIesProfile(std::string_view text, std::string *error)
    {
        // Keyword lines run until TILT=; the numeric block follows.
        std::size_t position = 0;
        std::string_view tilt;
        while (position < text.size())
        {
            const std::size_t end = std::min(text.find('\n', position), text.size());
            const auto line = Trim(text.substr(position, end - position));
            position = end + 1;
            if (StartsWithNoCase(line, "TILT="))
            {
                tilt = Trim(line.substr(5));
                break;
            }
        }
        if (tilt.empty())
        {
            Fail(error, "Not an IES file: no TILT line.");
            return std::nullopt;
        }
        NumberReader numbers(position < text.size() ? text.substr(position) : std::string_view{});
        float value = 0.0f;
        if (StartsWithNoCase(tilt, "INCLUDE"))
        {
            // Lamp-to-luminaire geometry, then the tilt table: tilt changes output only for lamps mounted at an angle
            // to their rating, which the renderer does not model, so it is read past.
            float geometry = 0.0f, count = 0.0f;
            if (!numbers.Next(geometry) || !numbers.Next(count) || count < 0.0f || count > 10000.0f)
            {
                Fail(error, "Malformed TILT=INCLUDE block.");
                return std::nullopt;
            }
            for (int index = 0; index < 2 * static_cast<int>(count); ++index)
                if (!numbers.Next(value))
                {
                    Fail(error, "Malformed TILT=INCLUDE block.");
                    return std::nullopt;
                }
        }
        // TILT=NONE, or a separate tilt file (also ignored, as above).
        float header[13];
        for (float &field : header)
            if (!numbers.Next(field))
            {
                Fail(error, "Truncated IES photometric header.");
                return std::nullopt;
            }
        const float candelaMultiplier = header[2];
        const int verticalCount = static_cast<int>(header[3]);
        const int horizontalCount = static_cast<int>(header[4]);
        const int photometricType = static_cast<int>(header[5]);
        const float ballastFactor = header[10];
        const float ballastLampFactor = header[11];
        if (photometricType != 1)
        {
            Fail(error, "Only type C photometry is supported (this file is type " +
                            std::string(photometricType == 2 ? "B" : photometricType == 3 ? "A" : "unknown") + ").");
            return std::nullopt;
        }
        if (verticalCount < 1 || horizontalCount < 1 || verticalCount > 4096 || horizontalCount > 4096)
        {
            Fail(error, "IES angle counts out of range.");
            return std::nullopt;
        }
        PhotometricProfile profile;
        profile.verticalAngles.resize(static_cast<std::size_t>(verticalCount));
        profile.horizontalAngles.resize(static_cast<std::size_t>(horizontalCount));
        profile.candela.resize(profile.verticalAngles.size() * profile.horizontalAngles.size());
        for (auto *list : {&profile.verticalAngles, &profile.horizontalAngles, &profile.candela})
            for (float &entry : *list)
                if (!numbers.Next(entry))
                {
                    Fail(error, "Truncated IES angle or candela table.");
                    return std::nullopt;
                }
        // Older files leave the ballast-lamp factor (the 1995 "future use" field) at 0 or 1; zero would black out the
        // light, so it only scales when positive.
        const float scale = std::max(candelaMultiplier, 0.0f) * (ballastFactor > 0.0f ? ballastFactor : 1.0f) *
                            (ballastLampFactor > 0.0f ? ballastLampFactor : 1.0f);
        for (float &entry : profile.candela)
            entry = std::max(entry * scale, 0.0f);
        if (!profile.IsValid())
        {
            Fail(error, "IES angles must ascend within 0-180 (vertical) and 0-360 (horizontal), with some light.");
            return std::nullopt;
        }
        return profile;
    }

    LightProfileTable BuildLightProfileTable(const PhotometricProfile &profile)
    {
        LightProfileTable table;
        table.values.assign(std::size_t(LightProfileTable::kVertical) * LightProfileTable::kHorizontal, 0.0f);
        float peak = 0.0f;
        for (std::uint32_t row = 0; row < LightProfileTable::kHorizontal; ++row)
            for (std::uint32_t column = 0; column < LightProfileTable::kVertical; ++column)
            {
                const float vertical = 180.0f * float(column) / float(LightProfileTable::kVertical - 1);
                const float horizontal = 360.0f * float(row) / float(LightProfileTable::kHorizontal - 1);
                const float candela = profile.Sample(vertical, horizontal);
                table.values[std::size_t(row) * LightProfileTable::kVertical + column] = candela;
                peak = std::max(peak, candela);
            }
        if (peak > 0.0f)
            for (float &entry : table.values)
                entry /= peak;
        table.peakCandela = profile.PeakCandela();
        // Solid-angle weighted mean: each column's band of the sphere has area proportional to sin(vertical); the last
        // row repeats the first, so it is left out.
        double sum = 0.0, weight = 0.0;
        for (std::uint32_t row = 0; row + 1 < LightProfileTable::kHorizontal; ++row)
            for (std::uint32_t column = 0; column < LightProfileTable::kVertical; ++column)
            {
                const double band = std::sin(3.14159265358979 * double(column) / double(LightProfileTable::kVertical - 1));
                sum += band * table.At(column, row);
                weight += band;
            }
        table.meanScale = weight > 0.0 ? float(sum / weight) : 0.0f;
        return table;
    }

    LightProfileHandle MakeLightProfileAsset(std::string reference, const PhotometricProfile &profile)
    {
        auto asset = std::make_shared<LightProfileAsset>();
        asset->reference = std::move(reference);
        asset->table = BuildLightProfileTable(profile);
        return asset;
    }
}
