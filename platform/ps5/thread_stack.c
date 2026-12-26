/* Linked with --wrap=pthread_create. Libraries that start threads without attributes
 * (std::thread in libtorrent and the web server) would get the system's default stack,
 * whose size on the PS5 is not documented. Give every such thread 1 MiB. */
#include <pthread.h>

int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    pthread_attr_t own;
    int err;

    if (attr) return __real_pthread_create(t, attr, fn, arg);
    if ((err = pthread_attr_init(&own)) != 0) return err;
    if ((err = pthread_attr_setstacksize(&own, 1 << 20)) == 0)
        err = __real_pthread_create(t, &own, fn, arg);
    pthread_attr_destroy(&own);
    return err;
}
