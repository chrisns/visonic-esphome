/* net_fence: a second, independent local-only guard for host test runs (macOS).
 *
 * Loaded into the host program with DYLD_INSERT_LIBRARIES, it stands between the program
 * and the C library's connect(), sendto() and bind(). A call that names an address
 * outside loopback is refused there and reported on stderr as "net_fence: refused ...".
 * A bind to "any address" is refused too.
 *
 * The firmware's own guard (vcore::is_loopback_ipv4, checked before socket()) should mean
 * this never has anything to refuse. The test asserts exactly that: no "refused" line.
 *
 * Build: clang -dynamiclib -O1 -o build/net_fence.dylib net_fence.c
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#define INTERPOSE(replacement, original) \
  __attribute__((used)) static struct { \
    const void *replacement_fn; \
    const void *original_fn; \
  } interpose_##original __attribute__((section("__DATA,__interpose"))) = {(const void *) &replacement, \
                                                                          (const void *) &original};

/* 1: loopback, or not an IP address at all (a local socket). 0: anything else. */
static int stays_local(const struct sockaddr *address, socklen_t length) {
  if (address == NULL)
    return 1;
  if (address->sa_family == AF_INET && length >= sizeof(struct sockaddr_in)) {
    struct sockaddr_in in4;
    memcpy(&in4, address, sizeof(in4));
    return (ntohl(in4.sin_addr.s_addr) >> 24) == 127;
  }
  if (address->sa_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {
    struct sockaddr_in6 in6;
    memcpy(&in6, address, sizeof(in6));
    return IN6_IS_ADDR_LOOPBACK(&in6.sin6_addr);
  }
  return address->sa_family != AF_INET && address->sa_family != AF_INET6;
}

static int fenced_connect(int fd, const struct sockaddr *address, socklen_t length) {
  if (!stays_local(address, length)) {
    fprintf(stderr, "net_fence: refused connect() to an address outside loopback\n");
    errno = ENETUNREACH;
    return -1;
  }
  return connect(fd, address, length);
}

static ssize_t fenced_sendto(int fd, const void *data, size_t size, int flags, const struct sockaddr *address,
                             socklen_t length) {
  if (!stays_local(address, length)) {
    fprintf(stderr, "net_fence: refused sendto() to an address outside loopback\n");
    errno = ENETUNREACH;
    return -1;
  }
  return sendto(fd, data, size, flags, address, length);
}

static int fenced_bind(int fd, const struct sockaddr *address, socklen_t length) {
  if (!stays_local(address, length)) {
    fprintf(stderr, "net_fence: refused bind() to an address outside loopback\n");
    errno = EACCES;
    return -1;
  }
  return bind(fd, address, length);
}

/* Says so when it is loaded, so that a run can prove the fence was really there. */
__attribute__((constructor)) static void announce(void) { fprintf(stderr, "net_fence: active\n"); }

INTERPOSE(fenced_connect, connect)
INTERPOSE(fenced_sendto, sendto)
INTERPOSE(fenced_bind, bind)
