/* The handful of system calls newlib needs on QEMU's riscv32 "virt" machine.
 * Output goes to the machine's first UART. Exit goes through its test device.
 * There is no file system: nothing can be opened or read. */
#include <errno.h>
#include <reent.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

#define UART0 ((volatile uint8_t *) 0x10000000u)
#define TEST_DEVICE ((volatile uint32_t *) 0x00100000u)

extern char __heap_start, __heap_end;
static char *heap_at = &__heap_start;

__attribute__((noreturn)) void board_exit(int code) {
  *TEST_DEVICE = code == 0 ? 0x5555u : (0x3333u | ((uint32_t) code << 16));
  for (;;) {
  }
}

/* This newlib build asks the system where its state block is. */
struct _reent *__getreent(void) { return _GLOBAL_REENT; }

void _exit(int code) { board_exit(code); }
void _init(void) {}
void _fini(void) {}

int _write(int fd, const char *data, int len) {
  (void) fd;
  for (int i = 0; i < len; i++)
    *UART0 = (uint8_t) data[i];
  return len;
}

void *_sbrk(ptrdiff_t more) {
  if (heap_at + more > &__heap_end) {
    errno = ENOMEM;
    return (void *) -1;
  }
  char *was = heap_at;
  heap_at += more;
  return was;
}

int _close(int fd) { (void) fd; return -1; }
int _fstat(int fd, struct stat *st) { (void) fd; st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void) fd; return 1; }
int _lseek(int fd, int offset, int whence) { (void) fd; (void) offset; (void) whence; return 0; }
int _read(int fd, char *data, int len) { (void) fd; (void) data; (void) len; return 0; }
int _kill(int pid, int sig) { (void) pid; (void) sig; errno = EINVAL; return -1; }
int _getpid(void) { return 1; }
