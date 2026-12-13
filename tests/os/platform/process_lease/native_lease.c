/* Real public API subprocess and cross-thread contender. No UI/renderer. */
#include <jce/os/platform/jce_single_instance.h>
#include <jce/os/platform/jce_host_paths.h>
#include <jce/os/core/jce_thread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct ThreadProbe {const char *path;JceProcessLeaseResult result;} ThreadProbe;
static void contender(void *arg){ThreadProbe *p=(ThreadProbe*)arg;JceProcessLease *lease=NULL;
 p->result=jce_process_lease_try_acquire(p->path,&lease);if(lease)jce_process_lease_try_release(&lease);}
static int check(const char *path,const char *app){JceProcessLease *a=NULL,*b=NULL,*duplicate=NULL;
 char second[4096];int n=snprintf(second,sizeof(second),"%s.other",path);if(n<0||(size_t)n>=sizeof(second))return 1;
 if(!jce_single_instance_lock(app))return 1;
 if(jce_process_lease_try_acquire(path,&a)!=JCE_PROCESS_LEASE_ACQUIRED)return 1;
 if(jce_process_lease_try_acquire(path,&duplicate)!=JCE_PROCESS_LEASE_BUSY||duplicate)return 1;
 ThreadProbe p={path,JCE_PROCESS_LEASE_INVALID};JceThread *t=jce_thread_create(contender,&p,"lease-contender");
 if(!t)return 1;jce_thread_join(t);if(p.result!=JCE_PROCESS_LEASE_BUSY)return 1;
 if(jce_process_lease_try_acquire(second,&b)!=JCE_PROCESS_LEASE_ACQUIRED)return 1;
 if(jce_process_lease_try_release(&a)!=JCE_PROCESS_LEASE_STATE_RETIRED||a)return 1;
 if(jce_process_lease_try_release(&b)!=JCE_PROCESS_LEASE_STATE_RETIRED||b)return 1;
 if(!jce_single_instance_is_locked())return 1;jce_single_instance_unlock();return 0;}
int main(int argc,char **argv){if(argc<3)return 2;const char *mode=argv[1];const char *path=argv[2];
 if(strcmp(mode,"folder")==0){char out[4096];if(!jce_host_get_app_data_folder("JCE",path,out,sizeof(out)))return 1;
 puts(out);return 0;}
 if(strcmp(mode,"check")==0)return argc==4?check(path,argv[3]):2;
 JceProcessLease *lease=NULL;JceProcessLeaseResult result=jce_process_lease_try_acquire(path,&lease);
 if(strcmp(mode,"try")==0){if(argc!=4)return 2;int expected=atoi(argv[3]);
 if(lease&&jce_process_lease_try_release(&lease)!=JCE_PROCESS_LEASE_STATE_RETIRED)return 1;
 printf("RESULT %d\n",(int)result);return result==expected?0:1;}
 if(strcmp(mode,"hold")!=0||result!=JCE_PROCESS_LEASE_ACQUIRED)return 1;
 puts("READY");fflush(stdout);(void)getchar();
 return jce_process_lease_try_release(&lease)==JCE_PROCESS_LEASE_STATE_RETIRED?0:1;}
