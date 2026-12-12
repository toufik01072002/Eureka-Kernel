#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/select.h>

#define IPC_DEV     "/dev/umts_ipc0"
#define FIFO_PATH   "/tmp/voice.fifo"
#define STATE_PATH  "/tmp/voice_state"

static uint8_t tx_seq = 0x60;
static char audio_mode[16] = "speaker";

static void set_state(const char *st, const char *num) {
    FILE *f = fopen(STATE_PATH, "w");
    if (f) {
        fprintf(f, "%s %s\n", st, num ? num : "");
        fclose(f);
    }
    chmod(STATE_PATH, 0666);
    printf("[STATE] %s %s\n", st, num ? num : "");
    fflush(stdout);
}

static int send_sipc(int fd, uint8_t main_cmd, uint8_t sub_cmd, uint8_t type, const uint8_t *payload, uint16_t plen) {
    uint8_t buf[512];
    uint16_t total_len = 7 + plen;
    if (total_len > sizeof(buf)) return -1;

    buf[0] = total_len & 0xFF;
    buf[1] = (total_len >> 8) & 0xFF;
    buf[2] = tx_seq++;
    buf[3] = 0x00;
    buf[4] = main_cmd;
    buf[5] = sub_cmd;
    buf[6] = type;
    if (plen > 0 && payload) memcpy(&buf[7], payload, plen);

    ssize_t w = write(fd, buf, total_len);
    printf("[TX] (n=%zd): ", w);
    for (int i = 0; i < (w > 24 ? 24 : w); i++) printf("%02X ", buf[i]);
    printf("\n");
    fflush(stdout);
    return (w == total_len) ? 0 : -1;
}

static void dial_number(int ipc_fd, const char *number) {
    uint8_t payload[91];
    memset(payload, 0, sizeof(payload));

    size_t nlen = strlen(number);
    if (nlen > 86) nlen = 86;

    payload[0] = 0x01; /* IPC_CALL_TYPE_VOICE */
    payload[1] = 0x01; /* IPC_CALL_IDENTITY_DEFAULT */
    payload[2] = (uint8_t)nlen;
    payload[3] = (number[0] == '+') ? 0x91 : 0x81; /* TON/NPI */
    memcpy(&payload[4], number, nlen);

    system("/usr/local/bin/voice-audio.sh speaker");
    if (send_sipc(ipc_fd, 0x02, 0x01, 0x01, payload, sizeof(payload)) == 0) {
        set_state("DIALING", number);
    }
}

int main(void) {
    int ipc_fd;
    printf("=== Demarrage service vocal Shannon 310 (a20-voice) ===\n");
    fflush(stdout);

    while ((ipc_fd = open(IPC_DEV, O_RDWR | O_NOCTTY)) < 0) {
        sleep(2);
    }
    printf("[OK] %s ouvert (fd=%d)\n", IPC_DEV, ipc_fd);
    fflush(stdout);

    /* Activer le domaine CS+PS (0x03 = voix + donnees) */
    uint8_t domain = 0x03;
    send_sipc(ipc_fd, 0x08, 0x0C, 0x03, &domain, 1);

    unlink(FIFO_PATH);
    mkfifo(FIFO_PATH, 0666);
    chmod(FIFO_PATH, 0666);
    int fifo_fd = open(FIFO_PATH, O_RDWR | O_NONBLOCK);

    set_state("IDLE", "");

    uint8_t rx[1024];
    char cmd[128];

    while (1) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ipc_fd, &rfds);
        FD_SET(fifo_fd, &rfds);
        int maxfd = (ipc_fd > fifo_fd) ? ipc_fd : fifo_fd;

        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) <= 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (FD_ISSET(ipc_fd, &rfds)) {
            ssize_t n = read(ipc_fd, rx, sizeof(rx));
            if (n > 0) {
                printf("[RX] (n=%zd): ", n);
                for (int i = 0; i < (n > 24 ? 24 : n); i++) printf("%02X ", rx[i]);
                printf("\n");
                fflush(stdout);

                if (n >= 7 && rx[4] == 0x02 && rx[5] == 0x02) {
                    set_state("RINGING", "Appel_entrant");
                } else if (n >= 10 && rx[4] == 0x02 && rx[5] == 0x05 && rx[8] == 0x02) {
                    set_state("ACTIVE", "En_cours");
                } else if (n >= 10 && rx[4] == 0x02 && rx[5] == 0x05 && (rx[8] == 0x01 || rx[8] == 0x05)) {
                    system("/usr/local/bin/voice-audio.sh off");
                    set_state("IDLE", "");
                }
            }
        }

        if (FD_ISSET(fifo_fd, &rfds)) {
            ssize_t n = read(fifo_fd, cmd, sizeof(cmd) - 1);
            if (n > 0) {
                cmd[n] = '\0';
                char *nl = strpbrk(cmd, "\r\n");
                if (nl) *nl = '\0';

                if (strncmp(cmd, "CALL ", 5) == 0) {
                    dial_number(ipc_fd, cmd + 5);
                } else if (strcmp(cmd, "ANSWER") == 0) {
                    system("/usr/local/bin/voice-audio.sh speaker");
                    send_sipc(ipc_fd, 0x02, 0x04, 0x01, NULL, 0);
                    set_state("ACTIVE", "En_cours");
                } else if (strcmp(cmd, "HANGUP") == 0) {
                    send_sipc(ipc_fd, 0x02, 0x03, 0x01, NULL, 0);
                    system("/usr/local/bin/voice-audio.sh off");
                    set_state("IDLE", "");
                } else if (strcmp(cmd, "SPEAKER") == 0) {
                    strcpy(audio_mode, "speaker");
                    system("/usr/local/bin/voice-audio.sh speaker");
                } else if (strcmp(cmd, "HANDSET") == 0) {
                    strcpy(audio_mode, "handset");
                    system("/usr/local/bin/voice-audio.sh handset");
                }
            }
        }
    }
    close(fifo_fd);
    close(ipc_fd);
    return 0;
}
