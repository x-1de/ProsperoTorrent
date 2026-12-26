/* accept4() is declared by the SDK headers but exported by no system module.
 * Used by cpp-httplib. The gap between the two calls only matters to a program
 * that forks and execs, which this one never does. */
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

int accept4(int s, struct sockaddr *restrict addr, socklen_t *restrict len, int flags)
{
    int fd = accept(s, addr, len);

    if (fd < 0) return -1;
    if ((flags & SOCK_CLOEXEC) && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) goto fail;
    if ((flags & SOCK_NONBLOCK) && fcntl(fd, F_SETFL, O_NONBLOCK) != 0) goto fail;
    return fd;
fail:
    close(fd);
    return -1;
}
