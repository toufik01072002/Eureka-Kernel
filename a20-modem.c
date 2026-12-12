#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/stat.h>
#include <arpa/inet.h>

#define FIFO_PATH   "/tmp/voice.fifo"
#define STATE_PATH  "/tmp/voice_state"

/* En-tête IPC exact utilisé par libsec-ril.so sur /dev/umts_ipc0 (7 octets) */
struct __attribute__((packed)) ipc_hdr {
    uint16_t len;        /* Longueur totale en little-endian (header 7B + payload) */
    uint8_t  msg_seq;    /* Numéro de séquence */
    uint8_t  ack_seq;    /* Acquittement */
    uint8_t  main_cmd;   /* Groupe de commande */
    uint8_t  sub_cmd;    /* Sous-commande */
    uint8_t  cmd_type;   /* Type */
};

/* Structure exacte DEFINE_PDP_CONTEXT (total = 148 octets -> payload = 141 octets) */
struct __attribute__((packed)) ril_define_pdp_payload {
    uint8_t enable;      /* 0x01 */
    uint8_t cid;         /* 0x01 */
    uint8_t pdp_type;    /* 0x02 = IPv4 */
    char    apn[138];    /* "djezzy.internet" + padding zéros */
};

/* Structure exacte PDP_CONTEXT (total = 112 octets -> payload = 105 octets) */
struct __attribute__((packed)) ril_pdp_context_payload {
    uint8_t enable;      /* 0x01 = activer */
    uint8_t cid;         /* 0x01 */
    uint8_t rest[103];   /* 103 octets à 0x00 */
};

/* Structure exacte réponse IP Shannon 310 (main=0x0D, sub=0x09, len=264) */
struct __attribute__((packed)) shannon_ip_config_payload {
    uint8_t cid;         /* offset 7 : 0x01 */
    uint8_t flags;       /* offset 8 : 0x07 */
    uint8_t prefix;      /* offset 9 : 0x20 (32) */
    uint8_t ip[4];       /* offset 10..13 */
    uint8_t dns1[4];     /* offset 14..17 */
    uint8_t dns2[4];     /* offset 18..21 */
};

/* Structure exacte désassemblée de IpcTxCallOriginate (libsec-ril.so SM-A205W) :
 * Header (7B) + Payload (92B) = 99 octets (0x63) */
struct __attribute__((packed)) ril_call_outgoing_payload {
    uint8_t clir;        /* +0 (sp+0x18) : 0x00 = Default CLIR */
    uint8_t call_type;   /* +1 (sp+0x19) : 0x01 = Voice */
    uint8_t num_len;     /* +2 (sp+0x1a) : Longueur du numéro (max 83) */
    uint8_t prefix;      /* +3 (sp+0x1b) : 0x11 = IPC_CALL_PREFIX_NONE, 0x21 = IPC_CALL_PREFIX_INTL ('+') */
    char    number[83];  /* +4..86 (sp+0x1c..0x6e) : Numéro ASCII + padding zéros */
    uint8_t cug[3];      /* +87..89 (sp+0x6f..0x71) : 0x00 */
    uint8_t emergency;   /* +90 (sp+0x72) : 0x00 = appel normal */
    uint8_t pad;         /* +91 (sp+0x73) : 0x00 (total payload = 92B) */
};

static int fd_ipc = -1;
static int fd_rfs = -1;
static uint8_t seq_id = 0x50;
static volatile int net_registered = 0;
static volatile int restore_4g_pending = 0;
static char saved_apn[128] = "djezzy.internet";
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;

static void set_voice_state(const char *st, const char *num)
{
    FILE *f = fopen(STATE_PATH, "w");
    if (f) {
        fprintf(f, "%s %s\n", st, num ? num : "");
        fclose(f);
    }
    chmod(STATE_PATH, 0666);
    printf("[VOICE STATE] %s %s\n", st, num ? num : "");
    fflush(stdout);
}

static void print_hex(const char *tag, const uint8_t *buf, ssize_t len)
{
    printf("%s (n=%zd): ", tag, len);
    for (ssize_t i = 0; i < len && i < 36; i++) {
        printf("%02X ", buf[i]);
    }
    if (len > 36) printf("...");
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
    else printf("[TX OK] %zd octets écrits\n", w);
    fflush(stdout);
    free(buf);
    pthread_mutex_unlock(&tx_lock);
    return (w == (ssize_t)total_len) ? 0 : -1;
}

static void activate_pdp_session(const char *apn)
{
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

static void dial_number(const char *number)
{
    struct ril_call_outgoing_payload call_req;
    memset(&call_req, 0, sizeof(call_req));

    size_t nlen = strlen(number);
    if (nlen > sizeof(call_req.number)) nlen = sizeof(call_req.number);

    call_req.clir      = 0x00; /* Default CLIR (+0) */
    call_req.call_type = 0x01; /* IPC_CALL_TYPE_VOICE (+1) */
    call_req.num_len   = (uint8_t)nlen; /* (+2) */
    call_req.prefix    = (number[0] == '+') ? 0x21 : 0x11; /* (+3) */
    memcpy(call_req.number, number, nlen); /* (+4..86) */
    call_req.emergency = 0x00; /* (+90) */

    system("/usr/local/bin/voice-audio.sh speaker &");
    if (send_ipc(0x02, 0x01, 0x01, &call_req, sizeof(call_req)) == 0) {
        set_voice_state("DIALING", number);
    }
}

static void configure_network(const struct shannon_ip_config_payload *cfg)
{
    char ip_str[INET_ADDRSTRLEN], dns1_str[INET_ADDRSTRLEN], dns2_str[INET_ADDRSTRLEN];
    char cmd[256];

    inet_ntop(AF_INET, cfg->ip,   ip_str,   sizeof(ip_str));
    inet_ntop(AF_INET, cfg->dns1, dns1_str, sizeof(dns1_str));
    inet_ntop(AF_INET, cfg->dns2, dns2_str, sizeof(dns2_str));

    printf("\n[4G] === CONNEXION 4G DJEZZY ETABLIE ===\n");
    printf("     IP   : %s\n", ip_str);
    printf("     DNS1 : %s\n", dns1_str);
    printf("     DNS2 : %s\n", dns2_str);
    fflush(stdout);

    if (cfg->ip[0] == 0) return;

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
    printf("[4G] Interface rmnet0 UP + Route par défaut + DNS configurés !\n\n");
    fflush(stdout);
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

                /* Enregistrement réseau (08 05) */
                if (h->main_cmd == 0x08 && h->sub_cmd == 0x05) {
                    net_registered = 1;
                }

                /* Configuration IP 4G (0D 09) */
                if (h->main_cmd == 0x0D && h->sub_cmd == 0x09 &&
                    n >= (ssize_t)(sizeof(struct ipc_hdr) + sizeof(struct shannon_ip_config_payload))) {
                    struct shannon_ip_config_payload *ipcfg =
                        (struct shannon_ip_config_payload *)(rx_buf + sizeof(struct ipc_hdr));
                    configure_network(ipcfg);
                }

                /* Appel entrant (02 02) */
                if (h->main_cmd == 0x02 && h->sub_cmd == 0x02) {
                    set_voice_state("RINGING", "Appel_entrant");
                }

                /* État d'appel (02 05) */
                if (h->main_cmd == 0x02 && h->sub_cmd == 0x05 && n >= 10) {
                    uint8_t call_state = rx_buf[8];
                    if (call_state == 0x02 || call_state == 0x03) {
                        set_voice_state("ACTIVE", "En_cours");
                    } else if (call_state == 0x01 || call_state == 0x05) {
                        system("/usr/local/bin/voice-audio.sh off &");
                        set_voice_state("IDLE", "");
                        restore_4g_pending = 1;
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
    if (fifo_fd < 0) {
        perror("[VOICE] Erreur ouverture FIFO");
        return NULL;
    }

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
                system("/usr/local/bin/voice-audio.sh speaker &");
                send_ipc(0x02, 0x04, 0x01, NULL, 0);
            } else if (strcmp(cmd, "HANGUP") == 0) {
                send_ipc(0x02, 0x03, 0x01, NULL, 0);
                system("/usr/local/bin/voice-audio.sh off &");
                set_voice_state("IDLE", "");
                restore_4g_pending = 1;
            } else if (strcmp(cmd, "SPEAKER") == 0) {
                system("/usr/local/bin/voice-audio.sh speaker &");
            } else if (strcmp(cmd, "HANDSET") == 0) {
                system("/usr/local/bin/voice-audio.sh handset &");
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

    printf("=== Démon Unifié 4G + Voix Shannon 310 (APN: %s) ===\n", apn);
    printf("Attente démarrage complet du modem (anti-EPERM)...\n");
    fflush(stdout);

    /* Boucle anti-EPERM : attend que le CP accepte le domaine CS+PS (08 0C) */
    uint8_t domain = 0x03;
    for (int attempt = 0; attempt < 20; attempt++) {
        if (send_ipc(0x08, 0x0C, 0x03, &domain, 1) == 0) {
            break;
        }
        sleep(1);
    }
    usleep(300000);

    /* 1. Allumage radio exact libsec-ril : 09 00 <seq> 00 01 07 01 02 02 */
    uint8_t pwr_on[2] = { 0x02, 0x02 };
    send_ipc(0x01, 0x07, 0x01, pwr_on, sizeof(pwr_on));

    printf("Attente accroche réseau Djezzy (max 8s)...\n");
    fflush(stdout);
    for (int i = 0; i < 8 && !net_registered; i++) {
        sleep(1);
    }

    /* 2. Activation session 4G initiale */
    activate_pdp_session(saved_apn);

    /* 3. Boucle de surveillance et relance automatique 4G après appel CSFB */
    while (1) {
        sleep(2);
        if (restore_4g_pending) {
            restore_4g_pending = 0;
            printf("[4G] Fin d'appel détectée -> Attente retour LTE (3s) et relance PDP...\n");
            fflush(stdout);
            sleep(3);
            activate_pdp_session(saved_apn);
        }
    }

    return 0;
}