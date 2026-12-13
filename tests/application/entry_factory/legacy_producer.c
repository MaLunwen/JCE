/* Legacy entry-symbol control only; never executed across differing layouts. */
#include <jce/application/jce_main.h>
JceAppDesc jce_app_get_desc(void){JceAppDesc desc={0};desc.name="legacy-entry";return desc;}
