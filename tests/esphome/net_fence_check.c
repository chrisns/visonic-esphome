/* Proof that net_fence works, without sending anything anywhere.
 * Run inside the fence it must see: a bind to "any address" refused (no packet is involved
 * in a bind), and a connect to a closed loopback port passed through to the system.
 * Exit status 0 when both hold. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
  struct sockaddr_in any;
  memset(&any, 0, sizeof(any));
  any.sin_family = AF_INET;
  any.sin_addr.s_addr = htonl(INADDR_ANY);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  const int bind_rc = bind(fd, (const struct sockaddr *) &any, sizeof(any));
  const int bind_errno = errno;
  close(fd);

  struct sockaddr_in local;
  memset(&local, 0, sizeof(local));
  local.sin_family = AF_INET;
  local.sin_port = htons(9); /* the discard port: nothing listens there */
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  fd = socket(AF_INET, SOCK_STREAM, 0);
  const int connect_rc = connect(fd, (const struct sockaddr *) &local, sizeof(local));
  const int connect_errno = errno;
  close(fd);

  const int fenced = bind_rc == -1 && bind_errno == EACCES;
  const int loopback_open = connect_rc == 0 || connect_errno == ECONNREFUSED;
  printf("net_fence_check: bind to any address %s, loopback connect %s\n", fenced ? "refused" : "ALLOWED",
         loopback_open ? "passed through" : "BLOCKED");
  return fenced && loopback_open ? 0 : 1;
}
