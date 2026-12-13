#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/stat.h>
#include <arpa/inet.h>

#define FIFO_PATH   "/tmp/voice.fifo"
#define STATE_PATH  "/tmp/voice_state"

struct __attribute__((packed)) ipc_hdr {
    uint16_t len;
    uint8_t  msg_seq;
    uint8_t  ack_seq;
    uint8_t  main_cmd;
    uint8_t  sub_cmd;
    uint8_t  cmd_type;
};

struct __attribute__((packed)) ril_define_pdp_payload {
    uint8_t enable;
    uint8_t cid;
    uint8_t pdp_type;
    char    apn[138];
};

struct __attribute__((packed)) ril_pdp_context_payload {
    uint8_t enable;
    uint8_t cid;
    uint8_t rest[103];
};

struct __attribute__((packed)) shannon_ip_config_payload {
    uint8_t cid;
    uint8_t flags;
    uint8_t prefix;
    uint8_t ip[4];
    uint8_t dns1[4];
    uint8_t dns2[4];
};

/* Structure exacte IpcTxCallOriginate extraite de libsec-ril.so (0x2e4548):
 * Payload = 99 octets (0x63) + 7 octets hdr SIPC5 = 106 octets (0x6A) */
struct __attribute__((packed)) ril_call_outgoing_payload {
    uint8_t  pad[7];     /* [sp+0x10..0x16] = 0x00 (7 octets alignement natif RIL) */
    uint16_t call_type;  /* [sp+0x17..0x18] = 0x0100 -> 00 01 (CallType::VOICE) */
    uint8_t  clir;       /* [sp+0x19]       = 0x00 (defaut reseau) */
    uint8_t  num_len;    /* [sp+0x1a]       = longueur numero */
    uint8_t  prefix;     /* [sp+0x1b]       = 0x11 si '+', sinon 0x21 */
    char     number[86]; /* [sp+0x1c..0x71] = numero ASCII */
    uint8_t  reserved;   /* [sp+0x72]       = 0x00 */
    uint8_t  param4;     /* [sp+0x73]       = 0x00 */
};

static int fd_ipc = -1;
static int fd_rfs = -1;
static uint8_t seq_id = 0x50;
static volatile int net_registered = 0;
static volatile int pdp_connected = 0;
static volatile int restore_4g_pending = 0;
static volatile int in_call = 0;
static char saved_apn[128] = "djezzy.internet";
static char active_number[64] = "";
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;

static void set_voice_state(const char *st, const char *num)
{
    FILE *f = fopen(STATE_PATH, "w");
    if (f) {
        if (num && num[0] != '\0')
            fprintf(f, "%s %s\n", st, num);
        else
            fprintf(f, "%s\n", st);
        fclose(f);
    }
    chmod(STATE_PATH, 0666);
    printf("[VOICE STATE] %s %s\n", st, num ? num : "");
    fflush(stdout);
}

static void wake_screen_and_launch_dialer(void)
{
    if (access("/tmp/oled_sleeping", F_OK) == 0) {
        unlink("/tmp/oled_sleeping");
        system("echo 180 > /sys/class/backlight/panel/brightness 2>/dev/null");
        system("DISPLAY=:0 xset dpms force on 2>/dev/null");
        system("killall -CONT fb_refresher 2>/dev/null");
    }
    system("pgrep -f dialer.py >/dev/null || (DISPLAY=:0 XAUTHORITY=/root/.Xauthority python3 /usr/local/bin/dialer.py &)");
}

static void print_hex(const char *tag, const uint8_t *buf, ssize_t len)
{
    printf("%s (n=%zd): ", tag, len);
    for (ssize_t i = 0; i < len && i < 48; i++) {
        printf("%02X ", buf[i]);
    }
    if (len > 48) printf("...");
    printf("\n");
    fflush(stdout);
}

static int send_ipc(uint8_t main_cmd, uint8_t sub_cmd, uint8_t cmd_type,
                    const void *payload, size_t payload_len)
{
    pthread_mutex_lock(&tx_lock);
    size_t total_len = sizeof(struct ipc_hdr) + payload_len;
    uint8_t *buf = calloc(1, total_len);
    if (!buf) {
        pthread_mutex_unlock(&tx_lock);
        return -1;
    }

    struct ipc_hdr *hdr = (struct ipc_hdr *)buf;
    hdr->len      = (uint16_t)total_len;
    hdr->msg_seq  = seq_id++;
    hdr->ack_seq  = 0;
    hdr->main_cmd = main_cmd;
    hdr->sub_cmd  = sub_cmd;
    hdr->cmd_type = cmd_type;

    if (payload && payload_len > 0) {
        memcpy(buf + sizeof(struct ipc_hdr), payload, payload_len);
    }

    print_hex("[TX]", buf, (ssize_t)total_len);
    ssize_t w = write(fd_ipc, buf, total_len);
    if (w < 0) perror("[TX ERR]");
    fflush(stdout);
    free(buf);
    pthread_mutex_unlock(&tx_lock);
    return (w == (ssize_t)total_len) ? 0 : -1;
}

static void init_sim_and_baseband(void)
{
    uint8_t lock_type = 0x01; /* PIN1 */
    printf("[SIM] Initialisation SIM & RIL Shannon 310...\n");
    fflush(stdout);

    send_ipc(0x0A, 0x01, 0x02, NULL, 0);        /* IPC_MISC_ME_VERSION GET */
    usleep(150000);
    send_ipc(0x05, 0x01, 0x02, NULL, 0);        /* IPC_SEC_SIM_STATUS GET */
    usleep(150000);
    send_ipc(0x05, 0x05, 0x02, &lock_type, 1);  /* IPC_SEC_LOCK_INFOMATION GET */
    usleep(150000);
    send_ipc(0x0A, 0x02, 0x02, NULL, 0);        /* IPC_MISC_ME_IMSI GET */
    usleep(250000);
}

static void query_network_status(void)
{
    send_ipc(0x08, 0x09, 0x02, NULL, 0); /* GET mode_sel */
    usleep(150000);
    send_ipc(0x08, 0x05, 0x02, NULL, 0); /* GET serving_network */
    usleep(150000);
    send_ipc(0x08, 0x08, 0x02, NULL, 0); /* GET service_domain */
}

static void set_network_mode(uint8_t mode)
{
    uint8_t svc_domain = 0x03; /* CS + PS */
    printf("[NET] Configuration domaine CS+PS (0x03) et mode reseau = 0x%02X...\n", mode);
    fflush(stdout);
    send_ipc(0x08, 0x08, 0x03, &svc_domain, 1);
    usleep(250000);
    send_ipc(0x08, 0x09, 0x03, &mode, 1);
    sleep(2);
    query_network_status();
}

static void set_modem_audio_path(int speaker)
{
    uint8_t path = speaker ? 0x02 : 0x01;
    uint8_t spkr = speaker ? 0x01 : 0x00;
    uint8_t vol[2] = { 0x01, 0x05 };

    send_ipc(0x09, 0x02, 0x03, &path, 1);
    usleep(50000);
    send_ipc(0x09, 0x05, 0x03, &spkr, 1);
    usleep(50000);
    send_ipc(0x09, 0x01, 0x03, vol, 2);
}

static void activate_pdp_session(const char *apn)
{
    pdp_connected = 0;

    struct ril_define_pdp_payload def_pdp;
    memset(&def_pdp, 0, sizeof(def_pdp));
    def_pdp.enable   = 1;
    def_pdp.cid      = 1;
    def_pdp.pdp_type = 0x02;
    strncpy(def_pdp.apn, apn, sizeof(def_pdp.apn) - 1);
    send_ipc(0x0D, 0x01, 0x03, &def_pdp, sizeof(def_pdp));
    sleep(1);

    struct ril_pdp_context_payload act_pdp;
    memset(&act_pdp, 0, sizeof(act_pdp));
    act_pdp.enable = 1;
    act_pdp.cid    = 1;
    send_ipc(0x0D, 0x04, 0x03, &act_pdp, sizeof(act_pdp));
}

static void dial_number(const char *raw_number)
{
    char clean[83];
    size_t j = 0;
    for (size_t i = 0; raw_number[i] && j < sizeof(clean) - 1; i++) {
        char c = raw_number[i];
        if (isdigit((unsigned char)c) || c == '+' || c == '*' || c == '#') {
            clean[j++] = c;
        }
    }
    clean[j] = '\0';
    if (j == 0) return;

    strncpy(active_number, clean, sizeof(active_number) - 1);
    active_number[sizeof(active_number) - 1] = '\0';

    struct ril_call_outgoing_payload call_req;
    memset(&call_req, 0, sizeof(call_req)); /* 99 octets exacts (0x63) */

    call_req.call_type = 0x0100; /* 00 01 en little-endian (CallType::VOICE) */
    call_req.clir      = 0x00;
    call_req.num_len   = (uint8_t)j;
    call_req.prefix    = (clean[0] == '+') ? 0x11 : 0x21;
    memcpy(call_req.number, clean, j);
    call_req.reserved  = 0x00;
    call_req.param4    = 0x00;

    in_call = 1;
    set_modem_audio_path(1);
    system("/usr/local/bin/voice-audio.sh speaker &");
    usleep(100000);

    if (send_ipc(0x02, 0x01, 0x01, &call_req, sizeof(call_req)) == 0) {
        set_voice_state("DIALING", active_number);
    }
}

static void configure_network(const struct shannon_ip_config_payload *cfg)
{
    char ip_str[INET_ADDRSTRLEN], dns1_str[INET_ADDRSTRLEN], dns2_str[INET_ADDRSTRLEN];
    char cmd[256];

    inet_ntop(AF_INET, cfg->ip,   ip_str,   sizeof(ip_str));
    inet_ntop(AF_INET, cfg->dns1, dns1_str, sizeof(dns1_str));
    inet_ntop(AF_INET, cfg->dns2, dns2_str, sizeof(dns2_str));

    if (cfg->ip[0] == 0) return;

    pdp_connected = 1;
    printf("\n[4G] === CONNEXION 4G DJEZZY ETABLIE (%s) ===\n", ip_str);
    fflush(stdout);

    system("ip link set rmnet0 down 2>/dev/null");
    system("ip addr flush dev rmnet0 2>/dev/null");
    snprintf(cmd, sizeof(cmd), "ip addr add %s/32 dev rmnet0", ip_str);
    system(cmd);
    system("ip link set rmnet0 up");
    system("ip route replace default dev rmnet0");

    FILE *f = fopen("/etc/resolv.conf", "w");
    if (f) {
        fprintf(f, "nameserver %s\n", dns1_str);
        if (cfg->dns2[0] != 0)
            fprintf(f, "nameserver %s\n", dns2_str);
        fprintf(f, "nameserver 8.8.8.8\n");
        fprintf(f, "nameserver 1.1.1.1\n");
        fclose(f);
    }
}

static void extract_caller_id(const uint8_t *rx_buf, ssize_t n, char *out, size_t out_sz)
{
    size_t k = 0;
    for (ssize_t i = sizeof(struct ipc_hdr); i < n && k < out_sz - 1; i++) {
        uint8_t c = rx_buf[i];
        if ((c >= '0' && c <= '9') || c == '+') {
            out[k++] = (char)c;
        } else if (k >= 3) {
            break;
        } else {
            k = 0;
        }
    }
    out[k] = '\0';
    if (k < 3) strncpy(out, "Inconnu", out_sz - 1);
}
static void *rx_thread_fn(void *arg)
{
    (void)arg;
    uint8_t rx_buf[4096];
    uint8_t rfs_buf[4096];
    struct pollfd pfds[2];
    pfds[0].fd = fd_ipc;
    pfds[0].events = POLLIN;
    pfds[1].fd = (fd_rfs >= 0) ? fd_rfs : -1;
    pfds[1].events = POLLIN;

    while (1) {
        int ret = poll(pfds, (fd_rfs >= 0) ? 2 : 1, 1000);
        if (ret > 0 && (pfds[0].revents & POLLIN)) {
            ssize_t n = read(fd_ipc, rx_buf, sizeof(rx_buf));
            if (n >= (ssize_t)sizeof(struct ipc_hdr)) {
                struct ipc_hdr *h = (struct ipc_hdr *)rx_buf;
                print_hex("[RX]", rx_buf, n);

                /* Notification SIM (0x05 / 0x01) */
                if (h->main_cmd == 0x05 && h->sub_cmd == 0x01 && n >= 9) {
                    printf("[SIM STATUS] state=0x%02X lock=0x%02X\n", rx_buf[7], rx_buf[8]);
                    fflush(stdout);
                }

                /* Notification IMSI (0x0A / 0x02) */
                if (h->main_cmd == 0x0A && h->sub_cmd == 0x02 && n >= 8) {
                    printf("[SIM IMSI] len=%u\n", rx_buf[7]);
                    fflush(stdout);
                }

                /* Notification reseau (0x08 / 0x05) */
                if (h->main_cmd == 0x08 && h->sub_cmd == 0x05 && n >= 10) {
                    net_registered = 1;
                    printf("[NET SERVING] act=0x%02X b8=0x%02X reg=0x%02X\n",
                           rx_buf[7], rx_buf[8], rx_buf[9]);
                    fflush(stdout);
                }

                /* Mode reseau actif (0x08 / 0x09) */
                if (h->main_cmd == 0x08 && h->sub_cmd == 0x09 && n >= 8) {
                    printf("[NET MODE] mode_sel=0x%02X\n", rx_buf[7]);
                    fflush(stdout);
                }

                /* Reception IP 4G (0x0D / 0x09) */
                if (h->main_cmd == 0x0D && h->sub_cmd == 0x09 &&
                    n >= (ssize_t)(sizeof(struct ipc_hdr) + sizeof(struct shannon_ip_config_payload))) {
                    struct shannon_ip_config_payload *ipcfg =
                        (struct shannon_ip_config_payload *)(rx_buf + sizeof(struct ipc_hdr));
                    configure_network(ipcfg);
                }

                /* Appel entrant explicite (0x02 / 0x02) */
                if (h->main_cmd == 0x02 && h->sub_cmd == 0x02) {
                    extract_caller_id(rx_buf, n, active_number, sizeof(active_number));
                    in_call = 1;
                    set_voice_state("RINGING", active_number);
                    wake_screen_and_launch_dialer();
                    system("/usr/local/bin/voice-audio.sh ring &");
                }

                /* Etat d'appel (0x02 / 0x05, 13 octets: [7]=type [8]=id [9]=dir [10]=status [11..12]=cause) */
                if (h->main_cmd == 0x02 && h->sub_cmd == 0x05 && n >= 11) {
                    uint8_t call_status = rx_buf[10];
                    uint8_t cause_lo    = (n >= 13) ? rx_buf[12] : 0;

                    if (call_status == 0x01) {
                        in_call = 1;
                        set_voice_state("DIALING", active_number);
                    } else if (call_status == 0x02) {
                        extract_caller_id(rx_buf, n, active_number, sizeof(active_number));
                        in_call = 1;
                        set_voice_state("RINGING", active_number);
                        wake_screen_and_launch_dialer();
                        system("/usr/local/bin/voice-audio.sh ring &");
                    } else if (call_status == 0x03) {
                        in_call = 1;
                        set_voice_state("ALERTING", active_number);
                    } else if (call_status == 0x04 && cause_lo == 0x00) {
                        in_call = 1;
                        set_modem_audio_path(1);
                        system("/usr/local/bin/voice-audio.sh speaker &");
                        set_voice_state("ACTIVE", active_number);
                    } else if (call_status == 0x05 || (call_status == 0x04 && cause_lo != 0x00)) {
                        system("/usr/local/bin/voice-audio.sh off &");
                        set_voice_state("ENDED", "Termine");
                        sleep(2);
                        set_voice_state("IDLE", "");
                        active_number[0] = '\0';
                        if (in_call) {
                            in_call = 0;
                            pdp_connected = 0;
                            restore_4g_pending = 1;
                        }
                    }
                }
            }
        }
        if (fd_rfs >= 0 && (pfds[1].revents & POLLIN)) {
            read(fd_rfs, rfs_buf, sizeof(rfs_buf));
        }
    }
    return NULL;
}

static void *fifo_thread_fn(void *arg)
{
    (void)arg;
    chmod("/tmp", 01777);
    unlink(FIFO_PATH);
    mkfifo(FIFO_PATH, 0666);
    chmod(FIFO_PATH, 0666);
    set_voice_state("IDLE", "");

    int fifo_fd = open(FIFO_PATH, O_RDWR);
    if (fifo_fd < 0) return NULL;

    char cmd[128];
    while (1) {
        ssize_t n = read(fifo_fd, cmd, sizeof(cmd) - 1);
        if (n > 0) {
            cmd[n] = '\0';
            char *nl = strpbrk(cmd, "\r\n");
            if (nl) *nl = '\0';
            if (strlen(cmd) == 0) continue;

            printf("[VOICE CMD] '%s'\n", cmd);
            fflush(stdout);

            if (strncmp(cmd, "CALL ", 5) == 0) {
                dial_number(cmd + 5);
            } else if (strcmp(cmd, "ANSWER") == 0) {
                in_call = 1;
                set_modem_audio_path(1);
                system("/usr/local/bin/voice-audio.sh speaker &");
                send_ipc(0x02, 0x04, 0x01, NULL, 0);
            } else if (strcmp(cmd, "HANGUP") == 0) {
                send_ipc(0x02, 0x03, 0x01, NULL, 0);
                system("/usr/local/bin/voice-audio.sh off &");
                set_voice_state("ENDED", "Raccroche");
                sleep(2);
                set_voice_state("IDLE", "");
                active_number[0] = '\0';
                if (in_call) {
                    in_call = 0;
                    pdp_connected = 0;
                    restore_4g_pending = 1;
                }
            } else if (strcmp(cmd, "SPEAKER") == 0) {
                set_modem_audio_path(1);
                system("/usr/local/bin/voice-audio.sh speaker &");
            } else if (strcmp(cmd, "HANDSET") == 0) {
                set_modem_audio_path(0);
                system("/usr/local/bin/voice-audio.sh handset &");
            } else if (strncmp(cmd, "NETMODE ", 8) == 0) {
                uint8_t m = (uint8_t)strtol(cmd + 8, NULL, 0);
                set_network_mode(m);
            } else if (strcmp(cmd, "NETSTAT") == 0) {
                query_network_status();
            } else if (strcmp(cmd, "PDP") == 0) {
                activate_pdp_session(saved_apn);
            }
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    const char *apn = (argc > 1) ? argv[1] : "djezzy.internet";
    strncpy(saved_apn, apn, sizeof(saved_apn) - 1);

    fd_ipc = open("/dev/umts_ipc0", O_RDWR | O_NOCTTY);
    if (fd_ipc < 0) {
        perror("Erreur ouverture /dev/umts_ipc0");
        return 1;
    }
    fd_rfs = open("/dev/umts_rfs0", O_RDWR | O_NOCTTY | O_NONBLOCK);

    pthread_t rx_tid, fifo_tid;
    pthread_create(&rx_tid, NULL, rx_thread_fn, NULL);
    pthread_create(&fifo_tid, NULL, fifo_thread_fn, NULL);

    uint8_t pwr_on[2] = { 0x02, 0x02 };
    for (int attempt = 0; attempt < 20; attempt++) {
        if (send_ipc(0x01, 0x07, 0x01, pwr_on, sizeof(pwr_on)) == 0) break;
        sleep(1);
    }

    sleep(1);
    /* 1. Initialisation SIM & IMSI */
    init_sim_and_baseband();

    /* 2. Domaine CS+PS combine (0x03) sans reset mode_sel */
    uint8_t svc_domain = 0x03;
    send_ipc(0x08, 0x08, 0x03, &svc_domain, 1);

    for (int i = 0; i < 8 && !net_registered; i++) sleep(1);
    activate_pdp_session(saved_apn);

    while (1) {
        sleep(2);
        if (restore_4g_pending && !in_call) {
            restore_4g_pending = 0;
            pdp_connected = 0;
            printf("[4G] Fin d'appel -> Attente retour LTE (12s) et reconnexion PDP...\n");
            fflush(stdout);
            sleep(12);

            for (int retry = 0; retry < 4 && !pdp_connected && !in_call; retry++) {
                printf("[4G] Tentative reconnexion PDP %d/4...\n", retry + 1);
                fflush(stdout);
                activate_pdp_session(saved_apn);
                for (int k = 0; k < 5 && !pdp_connected; k++) sleep(1);
            }
        }
    }
    return 0;
}
