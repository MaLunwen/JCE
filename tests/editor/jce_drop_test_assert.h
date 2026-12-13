#ifndef JCE_DROP_TEST_ASSERT_H
#define JCE_DROP_TEST_ASSERT_H
#ifndef JCE_DESKTOP_DROP_STANDALONE
#include <doctest.h>
#else
/* Post-build probe: the Release dependency graph has no doctest package.
 * Use the same fixture expressions and emit one outcome per named case. */
#include <cstdio>
#include <exception>
#include <vector>

namespace jce_drop_test {
struct Case {
    const char *name;
    void (*run)();
    Case(const char *label, void (*body)()) : name(label), run(body) { all().push_back(this); }
    static std::vector<const Case *> &all() { static std::vector<const Case *> list; return list; }
};
struct Required {};
inline unsigned failures = 0;
inline void check(bool ok, const char *expr, int line, const char *file, bool required) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr,"%s:%d: %s\n",file,line,expr);
    if (required) throw Required{};
}
}
#define JCE_DROP_CAT_IMPL(a,b) a##b
#define JCE_DROP_CAT(a,b) JCE_DROP_CAT_IMPL(a,b)
#define TEST_CASE(name) \
    static void JCE_DROP_CAT(drop_case_,__LINE__)(); \
    static const jce_drop_test::Case JCE_DROP_CAT(register_case_,__LINE__){name, JCE_DROP_CAT(drop_case_,__LINE__)}; \
    static void JCE_DROP_CAT(drop_case_,__LINE__)()
#define CHECK(...) jce_drop_test::check(bool((__VA_ARGS__)),#__VA_ARGS__,__LINE__,__FILE__,false)
#define REQUIRE(...) jce_drop_test::check(bool((__VA_ARGS__)),#__VA_ARGS__,__LINE__,__FILE__,true)
#define CHECK_FALSE(...) CHECK(!(__VA_ARGS__))
#define REQUIRE_FALSE(...) REQUIRE(!(__VA_ARGS__))

#ifdef DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
int main() {
    for (const auto *test : jce_drop_test::Case::all()) {
        const unsigned before = jce_drop_test::failures;
        try { test->run(); }
        catch (const jce_drop_test::Required &) {}
        catch (const std::exception &error) {
            std::fprintf(stderr,"%s: %s\n",test->name,error.what());
            ++jce_drop_test::failures;
        }
        std::printf("%s %s\n", test->name, jce_drop_test::failures == before ? "PASS" : "FAIL");
    }
    return jce_drop_test::failures ? 1 : 0;
}
#endif
#endif
#endif
