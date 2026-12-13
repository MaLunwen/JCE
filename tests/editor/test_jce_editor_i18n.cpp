// test_jce_editor_i18n.cpp — pure paths of the editor i18n facade.
//
// Verify the uninitialized-state contract and use a small in-memory PAK
// for the compact catalog and cross-locale query paths:
//
//   * jce_editor_i18n(key)          -> returns key unchanged
//   * jce_editor_i18n_or(key, fb)   -> returns fb (never key)
//   * jce_editor_i18n_lookup_locale -> returns NULL
//   * locale getters / setters      -> safe defaults / clamped writes
//   * jce_editor_i18n_id            -> deterministic "label###id" format
//   * jce_editor_i18n_combo         -> NUL-separated string suitable for
//                                       ImGui::Combo (immediate form)
//
// The whole TU compiles cleanly without ImGui because the editor i18n
// module only depends on jce_json + jce_pak_loader.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/jce_editor_i18n.h"
#include <jce/os/core/jce_alloc.h>
#include <jce/resource/jce_archive_writer.h>

#include <cstdio>
#include <cstring>
#include <string>

TEST_CASE("locale_count is zero before init (locales are runtime-discovered)")
{
    /* The compile-time locale enum was replaced by a registry populated by
       scanning the PAK for i18n/*.json; with no PAK loaded here, no locales
       are discovered yet. */
    CHECK(jce_editor_i18n_locale_count() == 0);
}

TEST_CASE("get_locale defaults to JCE_LOCALE_EN")
{
    CHECK(jce_editor_i18n_get_locale() == JCE_LOCALE_EN);
}

TEST_CASE("set_locale clamps out-of-range values")
{
    JceLocale before = jce_editor_i18n_get_locale();
    jce_editor_i18n_set_locale(static_cast<JceLocale>(-1));
    CHECK(jce_editor_i18n_get_locale() == before);
    jce_editor_i18n_set_locale(static_cast<JceLocale>(JCE_MAX_LOCALES + 5));
    CHECK(jce_editor_i18n_get_locale() == before);
}

TEST_CASE("uninitialized jce_editor_i18n returns the key unchanged")
{
    const char *r = jce_editor_i18n("some.key");
    REQUIRE(r != nullptr);
    CHECK(std::strcmp(r, "some.key") == 0);
}

TEST_CASE("uninitialized jce_editor_i18n is null-safe")
{
    const char *r = jce_editor_i18n(nullptr);
    REQUIRE(r != nullptr);
    CHECK(r[0] == '\0');
}

TEST_CASE("uninitialized jce_editor_i18n_or returns the fallback (not the key)")
{
    const char *r = jce_editor_i18n_or("missing.key", "Hello");
    REQUIRE(r != nullptr);
    CHECK(std::strcmp(r, "Hello") == 0);
}

TEST_CASE("uninitialized jce_editor_i18n_or with null fallback returns empty string")
{
    const char *r = jce_editor_i18n_or("k", nullptr);
    REQUIRE(r != nullptr);
    /* Contract: when uninitialized, the fallback path runs first; with a
       null fallback the function returns "" (does NOT fall back to key). */
    CHECK(r[0] == '\0');
}

TEST_CASE("uninitialized lookup_locale always returns NULL")
{
    CHECK(jce_editor_i18n_lookup_locale(JCE_LOCALE_EN,             "x") == nullptr);
    CHECK(jce_editor_i18n_lookup_locale(static_cast<JceLocale>(1), "x") == nullptr);
    CHECK(jce_editor_i18n_lookup_locale(static_cast<JceLocale>(-1), "x") == nullptr);
}

TEST_CASE("jce_editor_i18n_id formats key###suffix.key when both provided")
{
    /* Uninitialized: i18n("inspector.transform") -> "inspector.transform". */
    const char *r = jce_editor_i18n_id("inspector.transform", "uim");
    REQUIRE(r != nullptr);
    CHECK(std::strstr(r, "inspector.transform") != nullptr);
    CHECK(std::strstr(r, "###uim.inspector.transform") != nullptr);
}

TEST_CASE("jce_editor_i18n_id falls back to plain text when no id_suffix")
{
    const char *r = jce_editor_i18n_id("k", nullptr);
    REQUIRE(r != nullptr);
    /* Format: "k###k" (key embedded as ID for stability). */
    CHECK(std::strstr(r, "###k") != nullptr);
}

TEST_CASE("jce_editor_i18n_combo builds NUL-separated entries")
{
    const char *keys[] = { "alpha", "beta", "gamma" };
    const char *r = jce_editor_i18n_combo(keys, 3);
    REQUIRE(r != nullptr);
    /* Sequence: "alpha\0beta\0gamma\0\0" (since uninit returns keys). */
    CHECK(std::strcmp(r, "alpha") == 0);
    const char *p = r + std::strlen(r) + 1;
    CHECK(std::strcmp(p, "beta") == 0);
    p += std::strlen(p) + 1;
    CHECK(std::strcmp(p, "gamma") == 0);
}

TEST_CASE("shutdown is safe to call without init")
{
    jce_editor_i18n_shutdown();
    /* And idempotent. */
    jce_editor_i18n_shutdown();
    CHECK(true);
}

TEST_CASE("installed labels and qualified keys are searchable across locales")
{
    struct Fixture {
        JceArchiveWriter *writer = nullptr;
        void *blob = nullptr;
        JcePakArchive *pak = nullptr;
        ~Fixture()
        {
            jce_editor_i18n_shutdown();
            if (pak) jce_pak_close(pak);
            if (blob) jce_free(blob);
            if (writer) jce_archive_writer_destroy(writer);
        }
    } fixture;

    const char en[] = R"({"panel.project_settings.tab.project":"Project","menu.file":"File","menu.file":"Duplicate","command.publish":"Publish"})";
    const char fr[] = R"({"_meta.nativeName":"French","panel.project_settings.tab.project":"Projet","command.publish":"Publier {menu.file}","menu.file":"Fichier"})";
    const char zh[] = R"({"panel.project_settings.tab.project":"\u9879\u76ee","panel.project_settings.tab.build":"\u6784\u5efa","command.publish":"\u53d1\u5e03"})";
    JceArchiveWriterConfig config = {};
    config.emit_debug_paths = true;
    fixture.writer = jce_archive_writer_create(&config);
    REQUIRE(fixture.writer);
    REQUIRE(jce_archive_writer_add(fixture.writer, "i18n/en.json", en, sizeof en - 1));
    REQUIRE(jce_archive_writer_add(fixture.writer, "i18n/fr.json", fr, sizeof fr - 1));
    REQUIRE(jce_archive_writer_add(fixture.writer, "i18n/zh_cn.json", zh, sizeof zh - 1));
    size_t bytes = 0;
    REQUIRE(jce_archive_writer_finish(fixture.writer, &fixture.blob, &bytes));
    fixture.pak = jce_pak_open(fixture.blob, bytes);
    REQUIRE(fixture.pak);
    REQUIRE(jce_editor_i18n_init(fixture.pak));

    const char *key = "panel.project_settings.tab.project";
    const JceLocale fr_locale = jce_editor_i18n_locale_from_code("fr");
    const JceLocale zh_locale = jce_editor_i18n_locale_from_code("zh_cn");
    CHECK(jce_editor_i18n_locale_count() == 3);
    CHECK(jce_editor_i18n_get_locale() == JCE_LOCALE_EN);
    CHECK(std::strcmp(jce_editor_i18n_locale_native_name(fr_locale), "French") == 0);

    JceLocale matched = JCE_LOCALE_INVALID;
    CHECK(jce_editor_i18n_search_match(key, "Project", "Pro", &matched));
    CHECK(matched == JCE_LOCALE_INVALID);
    CHECK(jce_editor_i18n_search_match(key, nullptr, "panel.project_settings.tab.PRO", &matched));
    CHECK(matched == JCE_LOCALE_INVALID);
    CHECK_FALSE(jce_editor_i18n_search_match(key, nullptr, "panel.project_settings.tab.", &matched));
    CHECK_FALSE(jce_editor_i18n_search_match(key, nullptr, "panel.project_settings", &matched));
    CHECK_FALSE(jce_editor_i18n_search_match(key, nullptr, "panel.pro", &matched));
    CHECK(jce_editor_i18n_search_match(key, nullptr, "projet", &matched));
    CHECK(matched == fr_locale);
    CHECK(jce_editor_i18n_search_match(key, nullptr, "\xe9\xa1\xb9\xe7\x9b\xae", &matched));
    CHECK(matched == zh_locale);
    CHECK(jce_editor_i18n_search_match("command.publish", nullptr, "Publier Fichier", &matched));
    CHECK(matched == fr_locale);
    CHECK(jce_editor_i18n_search_match("command.publish", nullptr, "\xe5\x8f\x91\xe5\xb8\x83", &matched));
    CHECK(matched == zh_locale);
    CHECK(jce_editor_i18n_get_locale() == JCE_LOCALE_EN);
    CHECK(jce_editor_i18n_search_match("missing.key", "Custom Label", "CUSTOM", &matched));
    CHECK(matched == JCE_LOCALE_INVALID);
    CHECK_FALSE(jce_editor_i18n_search_match("missing.key", nullptr, "custom", &matched));
    CHECK(jce_editor_i18n_search_match(nullptr, nullptr, "", &matched));
    CHECK(matched == JCE_LOCALE_INVALID);

    const char *file_en = jce_editor_i18n_lookup_locale(JCE_LOCALE_EN, "menu.file");
    REQUIRE(file_en);
    CHECK(std::strcmp(file_en, "File") == 0);
    CHECK(jce_editor_i18n_lookup_locale(JCE_LOCALE_INVALID, key) == nullptr);
    CHECK(jce_editor_i18n_lookup_locale(zh_locale, "menu.file") == nullptr);
    jce_editor_i18n_set_locale(zh_locale);
    CHECK(std::strcmp(jce_editor_i18n("menu.file"), file_en) == 0);
    CHECK(jce_editor_i18n_search_match(key, nullptr, "projet", &matched));
    CHECK(matched == fr_locale);
    CHECK(jce_editor_i18n_get_locale() == zh_locale);
}

TEST_CASE("expanded PAK catalogs resolve region tags and one-level language fallback")
{
    JceArchiveWriterConfig config = {};
    config.emit_debug_paths = true;
    JceArchiveWriter *writer = jce_archive_writer_create(&config);
    REQUIRE(writer);
    auto add = [&](const char *path, const char *json) {
        REQUIRE(jce_archive_writer_add(writer, path, json, std::strlen(json)));
    };
    /* More than the old 32-locale limit; English deliberately added last. */
    char path[48];
    for (int i = 0; i < 34; ++i) {
        std::snprintf(path, sizeof(path), "i18n/x_%02d.json", i);
        add(path, R"({"value":"custom"})");
    }
    add("i18n/preview/es.json", R"({"menu.file":"shadowed preview"})");
    add("i18n/preview/xp.json", R"({"_meta.nativeName":"Preview","menu.file":"Partial","extra":"Ignored"})");
    add("i18n/preview/nested/xx.json", R"({"menu.file":"nested"})");
    add("i18n/es.json", R"({"menu.save":"Guardar","menu.file":"Archivo"})");
    add("i18n/es_419.json", R"({"_meta.nativeName":"Latinoam\u00e9rica","menu.save":"Guardar aqu\u00ed","toolbar.tip":"{menu.file}"})");
    add("i18n/pt.json", R"({"_meta.fallback":"pt_br","menu.file":"Ficheiro"})");
    add("i18n/pt_br.json", R"({"menu.save":"Salvar"})");
    add("i18n/no.json", R"({"menu.file":"Fil"})");
    add("i18n/zh_cn.json", R"({"menu.file":"F"})");
    add("i18n/zh_tw.json", R"({"menu.file":"W"})");
    std::string thai;
    for (int i = 0; i < 3500; ++i) thai += "\xe0\xb8\x81"; // U+0E01
    const std::string json = "{\"guide.long\":\"" + thai + "\",\"guide.expanded\":\"{guide.long}\"}";
    add("i18n/th.json", json.c_str());
    add("i18n/en.json", R"({"menu.file":"File","menu.save":"Save","menu.help":"Help"})");
    size_t size = 0;
    void *blob = nullptr;
    REQUIRE(jce_archive_writer_finish(writer, &blob, &size));
    JcePakArchive *pak = jce_pak_open(blob, size);
    REQUIRE(pak);
    REQUIRE(jce_editor_i18n_init(pak));

    CHECK(jce_editor_i18n_locale_count() == 44);
    const JceLocale latin = jce_editor_i18n_locale_from_code("es_419");
    const auto xp = jce_editor_i18n_locale_from_code("xp");
    REQUIRE(xp != JCE_LOCALE_EN);
    CHECK(jce_editor_i18n_locale_preview_percent(xp) == 33); // one of three English UI keys
    CHECK(jce_editor_i18n_locale_preview_percent(JCE_LOCALE_EN) == -1);
    CHECK(jce_editor_i18n_locale_preview_percent(JCE_LOCALE_INVALID) == -1);
    CHECK(jce_editor_i18n_locale_preview_percent(jce_editor_i18n_locale_from_code("es")) == -1);
    CHECK(jce_editor_i18n_locale_from_code("xx") == JCE_LOCALE_EN);
    jce_editor_i18n_set_locale(xp);
    CHECK(std::strcmp(jce_editor_i18n("menu.file"), "Partial") == 0);
    CHECK(std::strcmp(jce_editor_i18n("menu.help"), "Help") == 0);
    CHECK(latin != JCE_LOCALE_EN);
    CHECK(jce_editor_i18n_locale_from_code("ES-419") == latin);
    CHECK(jce_editor_i18n_locale_from_code("es-MX") == latin);
    CHECK(jce_editor_i18n_locale_from_code("es-Latn-MX") == latin);
    CHECK(jce_editor_i18n_locale_from_code("pt-BR-u-nu-latn") == jce_editor_i18n_locale_from_code("pt_br"));
    CHECK(jce_editor_i18n_locale_from_code("es-ES") != latin);
    CHECK(jce_editor_i18n_locale_from_code("x_33") != JCE_LOCALE_EN);
    CHECK(jce_editor_i18n_locale_from_code("nb-NO") == jce_editor_i18n_locale_from_code("no"));
    CHECK(jce_editor_i18n_locale_from_code("zh-Hant-HK") == jce_editor_i18n_locale_from_code("zh_tw"));
    CHECK(jce_editor_i18n_locale_from_code("not-a-catalog") == JCE_LOCALE_EN);
    jce_editor_i18n_set_locale(latin);
    CHECK(std::strcmp(jce_editor_i18n("menu.save"), "Guardar aqu\xc3\xad") == 0);
    CHECK(std::strcmp(jce_editor_i18n("toolbar.tip"), "Archivo") == 0);
    CHECK(std::strcmp(jce_editor_i18n("menu.help"), "Help") == 0);
    CHECK(jce_editor_i18n_lookup_locale(latin, "menu.file") == nullptr);
    jce_editor_i18n_set_locale(jce_editor_i18n_locale_from_code("pt-PT"));
    CHECK(std::strcmp(jce_editor_i18n("menu.file"), "Ficheiro") == 0);
    CHECK(std::strcmp(jce_editor_i18n("menu.save"), "Salvar") == 0);
    jce_editor_i18n_set_locale(jce_editor_i18n_locale_from_code("pt-BR"));
    CHECK(std::strcmp(jce_editor_i18n("menu.file"), "Ficheiro") == 0);
    CHECK(std::strcmp(jce_editor_i18n("menu.help"), "Help") == 0);

    jce_editor_i18n_set_locale(jce_editor_i18n_locale_from_code("th"));
    CHECK(thai == jce_editor_i18n("guide.long"));
    const std::string expanded = jce_editor_i18n("guide.expanded");
    CHECK(expanded.size() > 1024u);
    CHECK(thai.starts_with(expanded));
    CHECK(expanded.size() % 3 == 0u); // A buffer limit never splits the codepoint.

    jce_editor_i18n_shutdown();
    jce_pak_close(pak);
    jce_free(blob);
    jce_archive_writer_destroy(writer);
}

TEST_CASE("long localized widget labels keep the full ID and every combo item")
{
    std::string visible;
    for (int i = 0; i < 500; ++i) visible += "\xE0\xB8\x81";  // Thai ko kai
    const std::string suffix = "control";
    const char *label = jce_editor_i18n_id(visible.c_str(), suffix.c_str());
    CHECK(std::string(label) == visible + "###control." + visible);

    const char *choices[] = {visible.c_str(), "second", visible.c_str(), "fourth"};
    const char *list = jce_editor_i18n_combo(choices, 4);
    for (auto choice : choices) {
        REQUIRE(std::strcmp(list, choice) == 0);
        list += std::strlen(list) + 1;
    }
    CHECK(*list == 0);
    CHECK(jce_editor_i18n_combo(nullptr, 0)[1] == 0);
    jce_editor_i18n_shutdown();
}

TEST_CASE("Arabic UI labels and combo choices preserve logical lookup and stable IDs")
{
    const char *logical = "\xD9\x84\xD8\xA7";
    const char *shaped = "\xEF\xBB\xBB";
    CHECK(std::string(jce_editor_i18n(logical)) == logical);
    CHECK(std::string(jce_editor_i18n_id(logical, "field")) ==
          std::string(shaped) + "###field." + logical);
    const char *keys[] = {logical, "English"};
    const char *combo = jce_editor_i18n_combo(keys, 2);
    REQUIRE(std::string(combo) == shaped);
    CHECK(std::string(combo + std::strlen(combo) + 1) == "English");
}
