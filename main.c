#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <termios.h>

#define CLEAN_SCREEN "\x1b[2J"
#define CURSOR_HOME  "\x1b[H"
#define HIDE_CURSOR  "\x1b[?25l"
#define SHOW_CURSOR  "\x1b[?25h"

static struct termios old_termios;
static int terminal_saved = 0;

static void restore_terminal(void){
	if(terminal_saved){
		tcsetattr(STDIN_FILENO, TCSANOW, &old_termios);
	}
}
