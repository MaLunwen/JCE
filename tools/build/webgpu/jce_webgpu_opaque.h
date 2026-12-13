// Browser PBR specialization for depth-primed opaque draws. Keep the
// original layout, texture bindings and shader as the general fallback.
#ifndef JCE_WEBGPU_OPAQUE_H
#define JCE_WEBGPU_OPAQUE_H

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

struct JceWebGpuOpaque {
    struct Field {
        const char* name;
        // Empty means the whole vec4. Otherwise only direct scalar reads
        // of these components are specialized. Other components stay live.
        const char* lanes;
    };
    static constexpr Field fields[] = {
        {"u_lodFade", "w"}, {"u_emissiveFactor", "w"}, {"u_normalScale", ""},
        {"u_pbrLobes", ""}, {"u_pbrLobes2", ""}, {"u_sheenColor", ""},
        {"u_areaParams", "x"}, {"u_iesParams", "x"}, {"u_iblParams", "x"},
        {"u_giParams", "zw"}, {"u_ssaoParams", "xw"},
        // Optional tail. Keep the ordinary opaque path when a draw uses
        // cascades, wrap, rim, surface weather or fog in the same pass.
        {"u_csmSplits", "x"}, {"u_lookWrap", "xzw"},
        {"u_weatherSurface", "xy"}, {"u_fogParams", "x"}
    };
    static constexpr size_t total = sizeof(fields) / sizeof(fields[0]);
    static constexpr size_t count = total - 4;
    static_assert(total < 32, "specialization mask must fit in unsigned");
    // One-based byte offsets so zero initialization never admits a field.
    uint16_t offsets[total] = {};
    bool invalid = false;
    bool invalidLighting = false;

    void reflect(const char* name, uint16_t offset)
    {
        for (size_t i = 0; i < total; ++i) {
            if (std::strcmp(name, fields[i].name)) continue;
            if (offsets[i] || (offset & 15)) {
                if (i < count) invalid = true;
                else invalidLighting = true;
            } else offsets[i] = uint16_t(offset + 1);
            return;
        }
    }

    bool valid(size_t size, bool direct = false) const
    {
        if (invalid || (direct && invalidLighting)) return false;
        for (size_t i = 0; i < (direct ? total : count); ++i)
            if (!offsets[i] || size_t(offsets[i]) + 15 > size) return false;
        return true;
    }

    // Lighting is inspected only after matches() admitted the base lanes.
    // Keep the two checks disjoint so each scratch word is read once.
    bool matches(const uint8_t* data, size_t size) const
    {
        return data && !invalid && zeros(data, size, 0, count);
    }

    bool directLighting(const uint8_t* data, size_t size) const
    {
        return data && !invalidLighting && zeros(data, size, count, total);
    }

private:
    bool zeros(const uint8_t* data, size_t size, size_t first, size_t last) const
    {
        for (size_t i = first; i < last; ++i) {
            if (!offsets[i] || size_t(offsets[i]) + 15 > size) return false;
            const uint8_t* value = data + (offsets[i] - 1);
            const char* lane = fields[i].lanes;
            if (!*lane) lane = "xyzw";
            for (; *lane; ++lane) {
                // Match positive zero bit-for-bit. Negative zero and
                // non-finite inputs must still take the original path.
                uint32_t bits;
                const int index = *lane == 'w' ? 3 : *lane - 'x';
                std::memcpy(&bits, value + 4 * index, sizeof(bits));
                if (bits) return false;
            }
        }
        return true;
    }

    static bool ident(char c)
    {
        return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9');
    }

public:
    // Only accept shaderc's canonical fragment uniform block. Replace
    // complete read expressions, never declarations or generated local IDs.
    // Run once on a pipeline miss, never allocate on a draw.
    std::string source(std::string_view code, size_t size, bool direct = false) const
    {
        using View = std::string_view;
        constexpr View block = "@group(0u) @binding(1u) var<uniform> v : UniformBlock_1_1;";
        const size_t start = code.find(block);
        const size_t limit = direct ? total : count;
        if (!valid(size, direct) || start == View::npos ||
            code.find("@fragment") == View::npos || code.find("//") != View::npos ||
            code.find("/*") != View::npos) return {};
        std::string result;
        result.reserve(code.size());
        size_t copied = 0;
        unsigned seen = 0;
        for (size_t pos = start + block.size(); (pos = code.find('v', pos)) != View::npos; ++pos) {
            if (ident(code[pos-1]) || pos+1 >= code.size() || ident(code[pos+1])) continue;
            // A different binding or a local hiding the uniform block.
            if (code[pos+1] != '.' || code[pos-1] == '.' || code[pos-1] == '&') return {};
            const size_t first = pos + 2;
            size_t end = first;
            while (end < code.size() && ident(code[end])) ++end;
            const View name = code.substr(first, end - first);
            for (size_t i = 0; i < limit; ++i) {
                if (name != fields[i].name) continue;
                const char* lanes = fields[i].lanes;
                if (*lanes) {
                    if (end+2 > code.size() || code[end] != '.' ||
                        (end+2 < code.size() && ident(code[end+2])) ||
                        !code[end+1] || !std::strchr(lanes, code[end+1])) break;
                    end += 2;
                }
                result.append(code.data() + copied, pos - copied);
                result += *lanes ? "0.0f" : "vec4<f32>()";
                copied = end;
                seen |= 1u << i;
                break;
            }
        }
        if (seen != (1u << limit) - 1u) return {};
        result.append(code.data() + copied, code.size() - copied);
        return result;
    }
};
#endif
