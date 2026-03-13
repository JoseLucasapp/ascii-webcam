#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <termios.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>

#define CLEAN_SCREEN "\x1b[2J"
#define CURSOR_HOME  "\x1b[H"
#define HIDE_CURSOR  "\x1b[?25l"
#define SHOW_CURSOR  "\x1b[?25h"

static struct termios old_termios;
static int terminal_saved = 0;

typedef struct {
    void *start;
    size_t length;
} Buffer;

static volatile sig_atomic_t keep_running = 1;

static void restore_terminal(void){
	if(terminal_saved){
		tcsetattr(STDIN_FILENO, TCSANOW, &old_termios);
	}

	printf(SHOW_CURSOR);
	fflush(stdout);
}

static void setup_terminal_raw(void){
	struct termios raw;

	if(tcgetattr(STDIN_FILENO, &old_termios) == -1){
		perror("tcgetattr");
		exit(EXIT_FAILURE);
	}

	terminal_saved = 1;
	atexit(restore_terminal);

	raw = old_termios;
	raw.c_lflag &= ~(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;

	if(tcsetattr(STDIN_FILENO, TCSANOW, &raw) == -1){
		perror("tcsetattr");
		exit(EXIT_FAILURE);
	}
}


static int read_key_nonblocking(void){
	unsigned char ch;
	ssize_t n = read(STDIN_FILENO, &ch, 1);

	if(n== 1){
		return ch;
	}

	return -1;
}

static void handle_sigint(int sig) {
    (void)sig;
    keep_running = 0;
}

static void xioctl(int fd, unsigned long request, void *arg, const char *name) {
    int r;

    do {
        r = ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);

    if (r == -1) {
        perror(name);
        exit(EXIT_FAILURE);
    }
}


