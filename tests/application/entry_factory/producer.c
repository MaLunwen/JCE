/* Real public macro, compiled in the consumer's descriptor-header context. */
#include <jce/application/jce_main.h>
bool fixed_entry_prepare(void *user) { (void)user; return true; }
JceAppDesc fixed_entry_factory(void)
{
    JceAppDesc desc = {0};
    desc.name = "fixed-entry-consumer";
    desc.headless = true;
    desc.prepare_exit = fixed_entry_prepare;
    return desc;
}
JCE_MAIN(fixed_entry_factory)
