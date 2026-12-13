/* Entry ABI link-contract port. Actual SDL/JNI call sites have separate tests. */
#include <jce/application/jce_main.h>
int main(void)
{
#ifdef JCE_TEST_LEGACY_ENTRY_HOST
    JceAppDesc desc=jce_app_get_desc();(void)desc;
#else
    jce_app_register_desc_v1();
#endif
    return 0;
}
