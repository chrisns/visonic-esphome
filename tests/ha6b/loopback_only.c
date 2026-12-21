/* loopback_only: the guard that lets the 6b host binary carry the stock API server.
 *
 * The ESPHome API server binds "any address" and has no option to bind loopback. Loaded
 * into the host program with DYLD_INSERT_LIBRARIES, this library stands between the
 * program and the C library's bind(), connect() and sendto():
 *   - a bind to "any address" is turned into a bind to 127.0.0.1 (or ::1);
 *   - a bind, connect or sendto to any address outside loopback is refused.
 * It writes one line to stderr at load, "loopback_only: loaded", so that the run script can
 * refuse to go on when the guard did not load. The test then checks, from outside, the
 * address the program really listens on (lsof), so the guard's word is not the proof.
 *
 * This is tests/esphome/net_fence.c's idea with the one change the API server needs: an
 * "any" bind is rewritten, not refused. Spike B2 proved the rewrite (its loopback_guard.c).
 *
 * Build: clang -dynamiclib -O1 -o build/loopback_only.dylib loopback_only.c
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

__attribute__((constructor)) static void announce(void) { fprintf(stderr, "loopback_only: loaded\n"); }

/* 0: not an IP address, leave it. 1: allowed, `out` holds what to use. -1: refuse. */
static int judge(const struct sockaddr *address, socklen_t length, struct sockaddr_storage *out, int rewrite_any) {
  if (address == NULL)
    return 0;
  if (address->sa_family == AF_INET && length >= sizeof(struct sockaddr_in)) {
    struct sockaddr_in in4;
    memcpy(&in4, address, sizeof(in4));
    if (in4.sin_addr.s_addr == htonl(INADDR_ANY) && rewrite_any)
      in4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    else if ((ntohl(in4.sin_addr.s_addr) >> 24) != 127)
      return -1;
    memcpy(out, &in4, sizeof(in4));
    return 1;
  }
  if (address->sa_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {
    struct sockaddr_in6 in6;
    memcpy(&in6, address, sizeof(in6));
    if (IN6_IS_ADDR_UNSPECIFIED(&in6.sin6_addr) && rewrite_any)
      in6.sin6_addr = in6addr_loopback;
    else if (!IN6_IS_ADDR_LOOPBACK(&in6.sin6_addr))
      return -1;
    memcpy(out, &in6, sizeof(in6));
    return 1;
  }
  return 0;
}

static int guarded_bind(int fd, const struct sockaddr *address, socklen_t length) {
  struct sockaddr_storage fixed;
  const int verdict = judge(address, length, &fixed, 1);
  if (verdict < 0) {
    fprintf(stderr, "loopback_only: refused bind() outside loopback\n");
    errno = EACCES;
    return -1;
  }
  return bind(fd, verdict ? (const struct sockaddr *) &fixed : address, length);
}

static int guarded_connect(int fd, const struct sockaddr *address, socklen_t length) {
  struct sockaddr_storage fixed;
  if (judge(address, length, &fixed, 0) < 0) {
    fprintf(stderr, "loopback_only: refused connect() outside loopback\n");
    errno = ENETUNREACH;
    return -1;
  }
  return connect(fd, address, length);
}

static ssize_t guarded_sendto(int fd, const void *buffer, size_t size, int flags, const struct sockaddr *address,
                              socklen_t length) {
  struct sockaddr_storage fixed;
  if (judge(address, length, &fixed, 0) < 0) {
    fprintf(stderr, "loopback_only: refused sendto() outside loopback\n");
    errno = ENETUNREACH;
    return -1;
  }
  return sendto(fd, buffer, size, flags, address, length);
}

INTERPOSE(guarded_bind, bind)
INTERPOSE(guarded_connect, connect)
INTERPOSE(guarded_sendto, sendto)
