#pragma once
// Stand-in for lwIP's sockets.h. The types and constants are this machine's (the adapter only
// names them), the functions are the model's: tests/native/lwip/fake_lwip.cpp defines socket,
// connect, send, recv, select, getsockopt, setsockopt, getpeername, fcntl and close for this
// one test program, with lwIP's behaviour where it differs from the host's.
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
// lwIP's own value (lwip/sockets.h): it defines MSG_NOSIGNAL and ignores it.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x20
#endif
