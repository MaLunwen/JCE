// Internal to the staged browser renderer. Only specialize shaderc's
// canonical scalar/vector reads. In particular u_normalScale stays dynamic.
#ifndef JCE_WEBGL_MATERIAL_H
#define JCE_WEBGL_MATERIAL_H

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

struct JceWebGlMaterial {
    struct Field { const char* name; unsigned mask; };
    static constexpr Field fields[] = {
        {"u_lodFade", 8}, {"u_emissiveFactor", 8},
        {"u_pbrLobes", 15}, {"u_pbrLobes2", 15}, {"u_sheenColor", 15},
        {"u_areaParams", 1}, {"u_iesParams", 1}, {"u_iblParams", 1},
        {"u_giParams", 12}, {"u_ssaoParams", 9},
        {"u_csmSplits", 1}, {"u_lookWrap", 13},
        {"u_weatherSurface", 3}, {"u_fogParams", 1}
    };
    static constexpr size_t count = sizeof(fields) / sizeof(fields[0]);
    static_assert(count < 32, "material mask overflow");
    // A linked program owns its uniform locations. Never repurpose them
    // after registry replacement, including same-index handle reuse.
    uint16_t handles[count] = {};
    uint64_t revision = 1;

    void remove(uint16_t index) {
        for (auto& handle : handles)
            if (handle && handle - 1 == index) {
                handle = 0;
                ++revision;
            }
    }

    void add(uint16_t index, const char* name, bool vec4) {
        remove(index);
        for (size_t i = 0; i < count; ++i)
            if (std::strcmp(fields[i].name, name) == 0) {
                handles[i] = vec4 ? uint16_t(index + 1) : 0;
                ++revision;
                return;
            }
    }

    bool ready() const {
        for (auto handle : handles) if (!handle) return false;
        return true;
    }

    template<size_t N>
    bool matches(uint64_t linkedRevision, void* const (&uniforms)[N]) const {
        if (linkedRevision != revision) return false;
        uint32_t bits = 0;
        for (size_t i = 0; i < count; ++i) {
            const unsigned slot = unsigned(handles[i]) - 1;
            if (slot >= N || !uniforms[slot]) return false;
            const auto* p = static_cast<const uint8_t*>(uniforms[slot]);
            for (unsigned k = 0; k < 4; ++k) {
                if (!(fields[i].mask & (1u << k))) continue;
                uint32_t lane;
                std::memcpy(&lane, p + 4*k, sizeof(lane));
                bits |= lane;
            }
        }
        return bits == 0;
    }

    static bool ident(char c) {
        return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9');
    }

    // The provider adds a version/precision prologue separately. Inspect
    // only the original shaderc text, before any driver rewrites.
    static std::string source(std::string_view text) {
        using View = std::string_view;
        const size_t entry = text.find("void main ()");
        if (entry == View::npos || text.find('#') != View::npos ||
            text.find("//") != View::npos || text.find("/*") != View::npos ||
            text.find('\0') != View::npos) return {};
        const auto decls = text.substr(0, entry);
        for (const auto& field : fields) {
            const auto decl = std::string("uniform vec4 ") + field.name + ";";
            const auto pos = decls.find(decl);
            if (pos == View::npos || (pos && ident(decls[pos-1]))) return {};
        }
        unsigned seen = 0;
        std::string out;
        out.reserve(text.size());
        size_t copied = 0;
        for (size_t i = entry; (i = text.find("u_", i)) != View::npos; ++i) {
            if (ident(text[i-1])) continue;
            size_t end = i+2;
            while (end < text.size() && ident(text[end])) ++end;
            auto name = text.substr(i, end-i);
            for (size_t k = 0; k < count; ++k) {
                const auto& field = fields[k];
                if (name != field.name) continue;
                const auto prev = text.find_last_not_of(" \r\n\t", i-1);
                // Reject fields, shadowing declarations and unfamiliar forms.
                if (prev == View::npos || text[prev] == '.' || ident(text[prev]) ||
                    end+1 >= text.size() || text[end] != '.') return {};
                const auto lane = View("xyzw").find(text[end+1]);
                if (lane == View::npos) return {};
                if (field.mask != 15) {
                    if (!(field.mask & (1u << lane)) ||
                        (end+2 < text.size() && ident(text[end+2]))) break;
                    end += 2;
                }
                out.append(text.data()+copied, i-copied);
                out += field.mask == 15 ? "vec4(0.0)" : "0.0";
                copied = end;
                seen |= 1u << k;
                break;
            }
        }
        if (seen != (1u << count)-1) return {};
        out.append(text.data()+copied, text.size()-copied);
        return out;
    }
};
#endif
