#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CLEAR_SCREEN "\x1b[2J"
#define CURSOR_HOME  "\x1b[H"
#define HIDE_CURSOR  "\x1b[?25l"
#define SHOW_CURSOR  "\x1b[?25h"

typedef struct {
    void *start;
    size_t length;
} Buffer;

static volatile sig_atomic_t keep_running = 1;
static struct termios old_termios;
static int terminal_saved = 0;

static void handle_sigint(int sig) {
    (void)sig;
    keep_running = 0;
}

static void restore_terminal(void) {
    if (terminal_saved) {
        tcsetattr(STDIN_FILENO, TCSANOW, &old_termios);
    }

    printf(SHOW_CURSOR);
    fflush(stdout);
}

static void setup_terminal_raw(void) {
    struct termios raw;

    if (tcgetattr(STDIN_FILENO, &old_termios) == -1) {
        perror("tcgetattr");
        exit(EXIT_FAILURE);
    }

    terminal_saved = 1;
    atexit(restore_terminal);

    raw = old_termios;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == -1) {
        perror("tcsetattr");
        exit(EXIT_FAILURE);
    }
}

static int read_key_nonblocking(void) {
    unsigned char ch;
    ssize_t n = read(STDIN_FILENO, &ch, 1);
    return (n == 1) ? ch : -1;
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

static char *frame_to_ascii_yuyv(const uint8_t *frame, int width, int height, int out_w) {
    static const char *ramp = " .:-=+*#%@";
    const int ramp_len = 10;

    int out_h = (height * out_w) / (width * 2);
    if (out_h < 1) {
        out_h = 1;
    }

    size_t buf_size = (size_t)(out_h * (out_w + 1) + 1);
    char *ascii = malloc(buf_size);
    if (!ascii) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    char *p = ascii;

    for (int y = 0; y < out_h; y++) {
        int src_y = y * height / out_h;

        for (int x = 0; x < out_w; x++) {
            int src_x = x * width / out_w;

            int pair_x = (src_x / 2) * 4;
            int offset = src_y * width * 2 + pair_x;

            uint8_t Y = (src_x % 2 == 0) ? frame[offset] : frame[offset + 2];

            int idx = (Y * (ramp_len - 1)) / 255;
            *p++ = ramp[idx];
        }

        *p++ = '\n';
    }

    *p = '\0';
    return ascii;
}

static void save_ascii_to_file(const char *ascii) {
    time_t now = time(NULL);
    struct tm tm_now;

    localtime_r(&now, &tm_now);

    char filename[128];
    strftime(filename, sizeof(filename), "snapshot_%Y%m%d_%H%M%S.txt", &tm_now);

    FILE *fp = fopen(filename, "w");
    if (!fp) {
        perror("fopen");
        return;
    }

    fputs(ascii, fp);
    fclose(fp);

    printf("\x1b[H");
    printf("Salvo em: %s\n", filename);
    fflush(stdout);
    usleep(250000);
}

int main(int argc, char **argv) {
    const char *device = "/dev/video0";
    int width = 320;
    int height = 240;
    int ascii_width = 100;

    if (argc > 1) device = argv[1];
    if (argc > 2) width = atoi(argv[2]);
    if (argc > 3) height = atoi(argv[3]);
    if (argc > 4) ascii_width = atoi(argv[4]);

    signal(SIGINT, handle_sigint);
    setup_terminal_raw();

    int fd = open(device, O_RDWR);
    if (fd == -1) {
        perror("open");
        return EXIT_FAILURE;
    }

    struct v4l2_capability cap;
    xioctl(fd, VIDIOC_QUERYCAP, &cap, "VIDIOC_QUERYCAP");

    if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE)) {
        fprintf(stderr, "Dispositivo nao suporta captura de video\n");
        close(fd);
        return EXIT_FAILURE;
    }

    if (!(cap.capabilities & V4L2_CAP_STREAMING)) {
        fprintf(stderr, "Dispositivo nao suporta streaming\n");
        close(fd);
        return EXIT_FAILURE;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = width;
    fmt.fmt.pix.height = height;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;

    xioctl(fd, VIDIOC_S_FMT, &fmt, "VIDIOC_S_FMT");

    width = fmt.fmt.pix.width;
    height = fmt.fmt.pix.height;

    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        fprintf(stderr, "A camera nao aceitou YUYV nessa resolucao\n");
        close(fd);
        return EXIT_FAILURE;
    }

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    xioctl(fd, VIDIOC_REQBUFS, &req, "VIDIOC_REQBUFS");

    if (req.count < 2) {
        fprintf(stderr, "Buffers insuficientes\n");
        close(fd);
        return EXIT_FAILURE;
    }

    Buffer *buffers = calloc(req.count, sizeof(Buffer));
    if (!buffers) {
        perror("calloc");
        close(fd);
        return EXIT_FAILURE;
    }

    for (unsigned int i = 0; i < req.count; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        xioctl(fd, VIDIOC_QUERYBUF, &buf, "VIDIOC_QUERYBUF");

        buffers[i].length = buf.length;
        buffers[i].start = mmap(
            NULL,
            buf.length,
            PROT_READ | PROT_WRITE,
            MAP_SHARED,
            fd,
            buf.m.offset
        );

        if (buffers[i].start == MAP_FAILED) {
            perror("mmap");
            free(buffers);
            close(fd);
            return EXIT_FAILURE;
        }
    }

    for (unsigned int i = 0; i < req.count; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        xioctl(fd, VIDIOC_QBUF, &buf, "VIDIOC_QBUF");
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(fd, VIDIOC_STREAMON, &type, "VIDIOC_STREAMON");

    printf(CLEAR_SCREEN HIDE_CURSOR);
    fflush(stdout);

    char *last_ascii = NULL;

    while (keep_running) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(fd, &fds);

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 30000;

        int r = select(fd + 1, &fds, NULL, NULL, &tv);
        if (r == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("select");
            break;
        }

        int key = read_key_nonblocking();
        if (key == 'q' || key == 'Q') {
            break;
        } else if ((key == 's' || key == 'S') && last_ascii) {
            save_ascii_to_file(last_ascii);
        }

        if (r == 0) {
            continue;
        }

        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;

        xioctl(fd, VIDIOC_DQBUF, &buf, "VIDIOC_DQBUF");

        free(last_ascii);
        last_ascii = frame_to_ascii_yuyv(
            (const uint8_t *)buffers[buf.index].start,
            width,
            height,
            ascii_width
        );

        printf(CURSOR_HOME);
        printf("Camera ao vivo em ASCII | s = salvar | q = sair\n");
        printf("Device: %s | %dx%d | largura ASCII: %d\n\n", device, width, height, ascii_width);
        printf("%s", last_ascii);
        fflush(stdout);

        xioctl(fd, VIDIOC_QBUF, &buf, "VIDIOC_QBUF");
    }

    free(last_ascii);

    xioctl(fd, VIDIOC_STREAMOFF, &type, "VIDIOC_STREAMOFF");

    for (unsigned int i = 0; i < req.count; i++) {
        munmap(buffers[i].start, buffers[i].length);
    }

    free(buffers);
    close(fd);

    return 0;
}