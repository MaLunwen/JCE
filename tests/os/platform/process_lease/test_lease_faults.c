/* Complete first-party bodies with typed ports; not POSIX/XP execution proof. */
#include "unity.h"
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/platform/jce_single_instance.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "os/platform/jce_process_lease_native_internal.h"
static struct { unsigned allocs,live,opens,closes,locks,fail_alloc;
    bool open_fail,bad_type,close_fail,reused,reused_closed,locked;
    uint32_t error;int flags; } port;
static JceProcessLease *held;
static void *lease_alloc(size_t n){++port.allocs;if(port.allocs==port.fail_alloc)return NULL;
    void *p=malloc(n);if(p)++port.live;return p;}
static void lease_free(void *p){if(p){--port.live;free(p);}}
#define jce_malloc lease_alloc
#define jce_free lease_free
#if defined(JCE_TEST_LEASE_POSIX)
#include <sys/stat.h>
#define O_CREAT 0x100
#define O_RDWR 0x200
#define O_NOFOLLOW 0x400
#define O_CLOEXEC 0x800
#define O_NONBLOCK 0x1000
#define LOCK_EX 2
#define LOCK_NB 4
#define S_ISREG(mode) ((mode)==0100000)
static int port_open(const char *p,int f,int m){(void)p;(void)m;++port.opens;port.flags=f;
    if(port.open_fail){errno=EACCES;return -1;}return 77;}
static int port_stat(int fd,struct stat *s){(void)fd;memset(s,0,sizeof(*s));s->st_mode=port.bad_type?0:0100000;return 0;}
static int port_flock(int fd,int f){(void)fd;(void)f;++port.locks;
    if(port.locked){errno=EWOULDBLOCK;return -1;}return 0;}
static int port_close(int fd){(void)fd;++port.closes;if(port.reused&&port.closes>1)port.reused_closed=true;
    if(port.close_fail){errno=EINTR;return -1;}return 0;}
#define open port_open
#define fstat port_stat
#define flock port_flock
#define close port_close
#ifndef JCE_TEST_LEASE_NATIVE_OWNER
#define JCE_TEST_LEASE_NATIVE_OWNER "os/platform/jce_process_lease_posix.inc"
#endif
#else
#include <windows.h>
static int WINAPI port_convert(UINT cp,DWORD f,LPCCH in,int n,LPWSTR out,int cap)
{(void)cp;(void)f;(void)n;int size=(int)strlen(in)+1;if(out){if(cap<size)return 0;
 for(int i=0;i<size;++i)out[i]=(unsigned char)in[i];}return size;}
static HANDLE WINAPI port_open(LPCWSTR p,DWORD a,DWORD share,LPSECURITY_ATTRIBUTES sec,DWORD create,DWORD flags,HANDLE t)
{(void)p;(void)a;(void)t;++port.opens;port.flags=(int)flags;
 if(share||sec||create!=OPEN_ALWAYS)return INVALID_HANDLE_VALUE;
 return port.open_fail?INVALID_HANDLE_VALUE:(HANDLE)(uintptr_t)77;}
static BOOL WINAPI port_info(HANDLE h,LPBY_HANDLE_FILE_INFORMATION s)
{(void)h;memset(s,0,sizeof(*s));s->dwFileAttributes=port.bad_type?FILE_ATTRIBUTE_REPARSE_POINT:0;return TRUE;}
static DWORD WINAPI port_type(HANDLE h){(void)h;return FILE_TYPE_DISK;}
static DWORD WINAPI port_error(void){return port.error;}
static BOOL WINAPI port_close(HANDLE h){(void)h;++port.closes;return !port.close_fail;}
#define MultiByteToWideChar port_convert
#define CreateFileW port_open
#define GetFileInformationByHandle port_info
#define GetFileType port_type
#define GetLastError port_error
#define CloseHandle port_close
#ifndef JCE_TEST_LEASE_NATIVE_OWNER
#define JCE_TEST_LEASE_NATIVE_OWNER "os/platform/jce_process_lease_windows.inc"
#endif
#endif
#include JCE_TEST_LEASE_NATIVE_OWNER
#ifndef JCE_TEST_LEASE_LIFETIME_OWNER
#define JCE_TEST_LEASE_LIFETIME_OWNER "os/platform/jce_process_lease.c"
#endif
#include JCE_TEST_LEASE_LIFETIME_OWNER
void setUp(void){memset(&port,0,sizeof(port));held=NULL;}
void tearDown(void){/* Fake-native unresolved owners stay live through assertions. */
    if(held){lease_free(held);held=NULL;}TEST_ASSERT_EQUAL_UINT(0,port.live);}
static void complete_owner_retires_once(void){
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_ACQUIRED,jce_process_lease_try_acquire("C:/lease/writer.lock",&held));
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_OPEN,jce_process_lease_state(held));
#if defined(JCE_TEST_LEASE_POSIX)
    TEST_ASSERT_TRUE((port.flags&(O_NOFOLLOW|O_CLOEXEC))==(O_NOFOLLOW|O_CLOEXEC));TEST_ASSERT_EQUAL_UINT(1,port.locks);
#else
    TEST_ASSERT_TRUE((port.flags&FILE_FLAG_OPEN_REPARSE_POINT)!=0);
#endif
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_RETIRED,jce_process_lease_try_release(&held));TEST_ASSERT_NULL(held);
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_RETIRED,jce_process_lease_try_release(&held));TEST_ASSERT_EQUAL_UINT(1,port.closes);}
static void invalid_preserves_existing_owner(void){
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_ACQUIRED,jce_process_lease_try_acquire("C:/a",&held));JceProcessLease *original=held;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_INVALID,jce_process_lease_try_acquire("C:/b",&held));TEST_ASSERT_EQUAL_PTR(original,held);
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_RETIRED,jce_process_lease_try_release(&held));
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_INVALID,jce_process_lease_try_acquire("relative",&held));TEST_ASSERT_NULL(held);
    TEST_ASSERT_EQUAL_UINT(1,port.opens);TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_INVALID,jce_process_lease_try_release(NULL));}
static void allocation_precedes_native_open(void){
#if defined(JCE_TEST_LEASE_POSIX)
 const unsigned limit=2;
#else
 const unsigned limit=3;
#endif
 for(unsigned i=1;i<=limit;++i){port.allocs=0;port.fail_alloc=i;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_UNAVAILABLE,jce_process_lease_try_acquire("C:/a",&held));
    TEST_ASSERT_NULL(held);TEST_ASSERT_EQUAL_UINT(0,port.opens);TEST_ASSERT_EQUAL_UINT(0,port.live);}}
static void busy_is_not_other_io_failure(void){
#if defined(JCE_TEST_LEASE_POSIX)
    port.locked=true;
#else
    port.open_fail=true;port.error=ERROR_SHARING_VIOLATION;
#endif
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_BUSY,jce_process_lease_try_acquire("C:/a",&held));TEST_ASSERT_NULL(held);
#if defined(JCE_TEST_LEASE_POSIX)
    port.locked=false;port.open_fail=true;
#else
    port.error=ERROR_ACCESS_DENIED;
#endif
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_UNAVAILABLE,jce_process_lease_try_acquire("C:/a",&held));TEST_ASSERT_NULL(held);}
static void rejected_raw_handle_closes(void){port.bad_type=true;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_UNAVAILABLE,jce_process_lease_try_acquire("C:/a",&held));
    TEST_ASSERT_NULL(held);TEST_ASSERT_EQUAL_UINT(1,port.closes);}
static void rejected_raw_handle_close_failure_keeps_owner(void){port.bad_type=true;port.close_fail=true;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_UNAVAILABLE,jce_process_lease_try_acquire("C:/a",&held));
    TEST_ASSERT_NOT_NULL(held);TEST_ASSERT_EQUAL_UINT(1,port.live);
#if defined(JCE_TEST_LEASE_POSIX)
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_UNCERTAIN,jce_process_lease_try_release(&held));TEST_ASSERT_EQUAL_UINT(1,port.closes);
#else
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_OPEN,jce_process_lease_state(held));port.close_fail=false;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_RETIRED,jce_process_lease_try_release(&held));TEST_ASSERT_EQUAL_UINT(2,port.closes);
#endif
}
static void close_failure_retains_precise_state(void){
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_ACQUIRED,jce_process_lease_try_acquire("C:/a",&held));port.close_fail=true;
#if defined(JCE_TEST_LEASE_POSIX)
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_UNCERTAIN,jce_process_lease_try_release(&held));
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_UNCERTAIN,jce_process_lease_try_release(&held));TEST_ASSERT_EQUAL_UINT(1,port.closes);
#else
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_OPEN,jce_process_lease_try_release(&held));port.close_fail=false;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_RETIRED,jce_process_lease_try_release(&held));TEST_ASSERT_EQUAL_UINT(2,port.closes);
#endif
}
static void reused_fd_is_never_closed_again(void){
#if defined(JCE_TEST_LEASE_POSIX)
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_ACQUIRED,jce_process_lease_try_acquire("C:/a",&held));port.close_fail=true;port.reused=true;
    TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_UNCERTAIN,jce_process_lease_try_release(&held));port.close_fail=false;
    for(unsigned i=0;i<3;++i)TEST_ASSERT_EQUAL_INT(JCE_PROCESS_LEASE_STATE_UNCERTAIN,jce_process_lease_try_release(&held));
    TEST_ASSERT_EQUAL_UINT(1,port.closes);TEST_ASSERT_FALSE(port.reused_closed);
#endif
}
int main(void){UNITY_BEGIN();RUN_TEST(complete_owner_retires_once);RUN_TEST(invalid_preserves_existing_owner);
 RUN_TEST(allocation_precedes_native_open);RUN_TEST(busy_is_not_other_io_failure);RUN_TEST(rejected_raw_handle_closes);
 RUN_TEST(rejected_raw_handle_close_failure_keeps_owner);RUN_TEST(close_failure_retains_precise_state);
#if defined(JCE_TEST_LEASE_POSIX)
 RUN_TEST(reused_fd_is_never_closed_again);
#endif
 return UNITY_END();}
