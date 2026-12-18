// libshim_ct07_mutex: libmnl.so destroys one mutex twice when GPS stops.
// Android 11 bionic aborts on that; Android 6 returned EBUSY. Its import is
// renamed to pthread_mutex_destrox (patches/blobs/mnl_mutex.py).
#include <errno.h>
#include <pthread.h>
#include <stdint.h>

int ct07_mutex_destrox(pthread_mutex_t* m) __asm__("pthread_mutex_destrox");
int ct07_mutex_destrox(pthread_mutex_t* m) {
    // bionic stores 0xffff in the mutex state (the first 16 bits) once it is
    // destroyed (pthread_mutex.cpp, IsMutexDestroyed).
    if (*(volatile uint16_t*)m == 0xffff) return EBUSY;
    return pthread_mutex_destroy(m);
}
