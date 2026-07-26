/*
 * RP6502 Chat client — dial server with Hayes modem (RIA-W only).
 */

#include <rp6502.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_HOST "192.168.68.50"
#define DEFAULT_PORT "2323"

static int modem_fd = -1;
static int con_fd = -1;
static char g_buf[256];
static char g_nick[20];
static char g_host[64];
static char g_port[12];
static char g_line[160];

static void yield_frames(unsigned n)
{
    while (n) {
        unsigned char v = RIA.vsync;
        while (RIA.vsync == v)
            ;
        --n;
    }
}

static void modem_write_str(const char *s)
{
    write(modem_fd, s, strlen(s));
}

static int modem_wait_for(const char *needle, unsigned frames)
{
    unsigned len = 0;
    g_buf[0] = '\0';
    while (frames) {
        int n = read(modem_fd, g_buf + len, (int)(sizeof(g_buf) - 1 - len));
        if (n > 0) {
            write(STDOUT_FILENO, g_buf + len, (unsigned)n);
            len += (unsigned)n;
            if (len >= sizeof(g_buf) - 1)
                len = sizeof(g_buf) - 1;
            g_buf[len] = '\0';
            if (strstr(g_buf, needle) != NULL)
                return 1;
            if (strstr(g_buf, "NO CARRIER") || strstr(g_buf, "ERROR") ||
                strstr(g_buf, "BUSY") || strstr(g_buf, "NO ANSWER"))
                return 0;
        }
        yield_frames(1);
        --frames;
    }
    return 0;
}

static int modem_cmd(const char *cmd, const char *expect, unsigned frames)
{
    modem_write_str(cmd);
    modem_write_str("\r");
    return modem_wait_for(expect, frames);
}

static void trim_newline(char *s)
{
    unsigned i = strlen(s);
    while (i) {
        --i;
        if (s[i] != '\n' && s[i] != '\r')
            break;
        s[i] = '\0';
    }
}

static void pause_exit(const char *msg)
{
    if (msg && msg[0])
        puts(msg);
    puts("Press Enter to exit.");
    fflush(stdout);
    fgets(g_line, sizeof(g_line), stdin);
}

static int dial(void)
{
    modem_fd = open("AT:", O_RDWR);
    if (modem_fd < 0) {
        puts("No modem (AT:). Need RP6502-RIA-W + Wi-Fi.");
        puts("Emulator cannot dial. Use browser or nc on the Mac.");
        return 0;
    }
    if (!modem_cmd("AT\\N0", "OK", 120)) {
        puts("\nModem AT\\N0 failed.");
        return 0;
    }
    strcpy(g_buf, "ATD");
    strcat(g_buf, g_host);
    strcat(g_buf, ":");
    strcat(g_buf, g_port);
    printf("\nDialing %s:%s ...\n", g_host, g_port);
    if (!modem_cmd(g_buf, "CONNECT", 600)) {
        puts("\nDial failed.");
        return 0;
    }
    puts("\nConnected.");
    return 1;
}

static void chat_loop(void)
{
    int n;
    modem_write_str(g_nick);
    modem_write_str("\r\n");

    con_fd = open("CON:", O_RDONLY);
    if (con_fd < 0) {
        puts("Cannot open CON:");
        return;
    }
    puts("Type messages. /menu for main menu. /quit to hang up.");

    for (;;) {
        n = read(modem_fd, g_buf, sizeof(g_buf));
        if (n > 0)
            write(STDOUT_FILENO, g_buf, (unsigned)n);

        n = read(con_fd, g_line, sizeof(g_line) - 1);
        if (n > 0) {
            g_line[n] = '\0';
            trim_newline(g_line);
            if (g_line[0] == '\0') {
                yield_frames(1);
                continue;
            }
            if (!strcmp(g_line, "/quit")) {
                modem_write_str("/quit\r\n");
                break;
            }
            modem_write_str(g_line);
            modem_write_str("\r\n");
        }
        yield_frames(1);
    }
    close(con_fd);
}

void main(void)
{
    puts("=== RP6502 Chat ===");

    fputs("Nickname: ", stdout);
    fflush(stdout);
    if (!fgets(g_nick, sizeof(g_nick), stdin))
        return;
    trim_newline(g_nick);
    if (!g_nick[0]) {
        pause_exit("Need a nickname.");
        return;
    }

    printf("Server IP [%s]: ", DEFAULT_HOST);
    fflush(stdout);
    if (!fgets(g_host, sizeof(g_host), stdin))
        return;
    trim_newline(g_host);
    if (!g_host[0])
        strcpy(g_host, DEFAULT_HOST);

    printf("Port [%s]: ", DEFAULT_PORT);
    fflush(stdout);
    if (!fgets(g_port, sizeof(g_port), stdin))
        return;
    trim_newline(g_port);
    if (!g_port[0])
        strcpy(g_port, DEFAULT_PORT);

    if (!dial()) {
        if (modem_fd >= 0)
            close(modem_fd);
        pause_exit(NULL);
        return;
    }

    chat_loop();
    modem_write_str("+++");
    yield_frames(60);
    modem_cmd("ATH", "OK", 120);
    close(modem_fd);
    pause_exit("Disconnected.");
}
