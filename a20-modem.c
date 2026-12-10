#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <arpa/inet.h>

/* En-tête TX (9 octets : 0x7F + 0x00 + len(=total-2) + msg_seq + ack_seq + main + sub + type) */
struct __attribute__((packed)) ipc_tx_hdr {
    uint8_t  start;      /* 0x7F */
    uint8_t  config;     /* 0x00 */
    uint16_t len;        /* Longueur en little-endian EXCLUANT start et config (total_len - 2) */
    uint8_t  msg_seq;    /* Numéro de séquence */
    uint8_t  ack_seq;    /* Acquittement */
    uint8_t  main_cmd;   /* Groupe de commande */
    uint8_t  sub_cmd;    /* Sous-commande */
    uint8_t  cmd_type;   /* Type */
};

/* En-tête RX (7 octets : le pilote modem_v1 retire 0x7F 0x00 au read) */
struct __attribute__((packed)) ipc_rx_hdr {
    uint16_t len;
    uint8_t  msg_seq;
    uint8_t  ack_seq;
    uint8_t  main_cmd;
    uint8_t  sub_cmd;
    uint8_t  cmd_type;
};

/* Groupes IPC exacts confirmés par vos trames RX (main=0x08 et main=0x0D) */
#define IPC_GROUP_PWR         0x01
#define IPC_PWR_PHONE_STATE   0x02

#define IPC_GROUP_NET         0x08
#define IPC_NET_REGIST        0x05

#define IPC_GROUP_GPRS        0x0D
#define IPC_GPRS_DEFINE_PDP   0x01
#define IPC_GPRS_PDP_CONTEXT  0x04
#define IPC_GPRS_IP_CONFIG    0x05
#define IPC_GPRS_CALL_STATUS  0x06

/* Types de commandes */
#define IPC_TYPE_EXEC         0x01
#define IPC_TYPE_GET          0x02
#define IPC_TYPE_SET          0x03

/* Payloads */
struct __attribute__((packed)) ipc_pwr_phone_state_set {
    uint16_t state; /* 0x0202 = NORMAL / ONLINE */
};

struct __attribute__((packed)) ipc_gprs_define_pdp_set {
    uint8_t enable;
    uint8_t cid;
    uint8_t magic;      /* 0x02 = IPv4 */
    char    apn[124];
};

struct __attribute__((packed)) ipc_gprs_pdp_context_set {
    uint8_t enable;     /* 1 = activer */
    uint8_t cid;
    uint8_t magic1;     /* 0x13 */
    uint8_t magic2;     /* 0x00 */
    char    user[32];
    char    pass[32];
    uint8_t unk[16];
    uint8_t auth_type;  /* 0 = NONE */
};

struct __attribute__((packed)) ipc_gprs_ip_config_noti {
    uint8_t cid;
    uint8_t field_flag;
    uint8_t unk1;
    uint8_t ip[4];
    uint8_t dns1[4];
    uint8_t dns2[4];
    uint8_t gw[4];
    uint8_t mask[4];
};

static uint8_t seq_id = 1;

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

static int send_ipc(int fd, uint8_t main_cmd, uint8_t sub_cmd, uint8_t cmd_type,
                    const void *payload, size_t payload_len)
{
    size_t total_len = sizeof(struct ipc_tx_hdr) + payload_len;
    uint8_t *buf = calloc(1, total_len);
    if (!buf) return -1;

    struct ipc_tx_hdr *hdr = (struct ipc_tx_hdr *)buf;
    hdr->start    = 0x7F;
    hdr->config   = 0x00;
    hdr->len      = (uint16_t)(total_len - 2);
    hdr->msg_seq  = seq_id++;
    hdr->ack_seq  = 0;
    hdr->main_cmd = main_cmd;
    hdr->sub_cmd  = sub_cmd;
    hdr->cmd_type = cmd_type;

    if (payload && payload_len > 0) {
        memcpy(buf + sizeof(struct ipc_tx_hdr), payload, payload_len);
    }

    print_hex("[TX]", buf, (ssize_t)total_len);
    ssize_t w = write(fd, buf, total_len);
    if (w < 0) perror("[TX ERR]");
    else printf("[TX OK] %zd octets écrits\n", w);
    fflush(stdout);
    free(buf);
    return (w == (ssize_t)total_len) ? 0 : -1;
}

static void configure_network(const struct ipc_gprs_ip_config_noti *cfg)
{
    char ip_str[INET_ADDRSTRLEN], dns1_str[INET_ADDRSTRLEN], dns2_str[INET_ADDRSTRLEN];
    char cmd[256];

    inet_ntop(AF_INET, cfg->ip,   ip_str,   sizeof(ip_str));
    inet_ntop(AF_INET, cfg->dns1, dns1_str, sizeof(dns1_str));
    inet_ntop(AF_INET, cfg->dns2, dns2_str, sizeof(dns2_str));

    printf("\n[4G] Configuration IP reçue du modem Shannon 310 :\n");
    printf("     IP   : %s\n", ip_str);
    printf("     DNS1 : %s\n", dns1_str);
    printf("     DNS2 : %s\n", dns2_str);
    fflush(stdout);

    if (cfg->ip[0] == 0) {
        printf("[4G] IP nulle reçue, attente du paquet suivant...\n");
        return;
    }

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
        fprintf(f, "nameserver 1.1.1.1\n");
        fclose(f);
    }
    printf("[4G] Interface rmnet0 active et route par défaut configurée !\n\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *apn = (argc > 1) ? argv[1] : "djezzy.internet";
    int fd_ipc = open("/dev/umts_ipc0", O_RDWR | O_NOCTTY);
    if (fd_ipc < 0) {
        perror("Erreur ouverture /dev/umts_ipc0");
        return 1;
    }

    int fd_rfs = open("/dev/umts_rfs0", O_RDWR | O_NOCTTY | O_NONBLOCK);

    printf("=== Démarrage connexion 4G Exynos 7884 (APN: %s) ===\n", apn);
    printf("Attente démarrage modem Shannon 310 (5s)...\n");
    fflush(stdout);
    sleep(5);

    /* 1. Passage radio en mode NORMAL */
    struct ipc_pwr_phone_state_set pwr = { .state = 0x0202 };
    send_ipc(fd_ipc, IPC_GROUP_PWR, IPC_PWR_PHONE_STATE, IPC_TYPE_EXEC, &pwr, sizeof(pwr));
    sleep(2);

    /* 2. Définition du contexte PDP (CID 1 = djezzy.internet) */
    struct ipc_gprs_define_pdp_set def_pdp;
    memset(&def_pdp, 0, sizeof(def_pdp));
    def_pdp.enable = 1;
    def_pdp.cid    = 1;
    def_pdp.magic  = 0x02;
    strncpy(def_pdp.apn, apn, sizeof(def_pdp.apn) - 1);
    send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_DEFINE_PDP, IPC_TYPE_SET, &def_pdp, sizeof(def_pdp));
    sleep(2);

    /* 3. Activation de la session Data (CID 1) */
    struct ipc_gprs_pdp_context_set act_pdp;
    memset(&act_pdp, 0, sizeof(act_pdp));
    act_pdp.enable    = 1;
    act_pdp.cid       = 1;
    act_pdp.magic1    = 0x13;
    act_pdp.auth_type = 0;
    send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));

    /* 4. Boucle d'écoute */
    uint8_t rx_buf[4096];
    uint8_t rfs_buf[4096];
    struct pollfd pfds[2];
    pfds[0].fd = fd_ipc;
    pfds[0].events = POLLIN;
    pfds[1].fd = (fd_rfs >= 0) ? fd_rfs : -1;
    pfds[1].events = POLLIN;

    int pdp_retried = 0;
    while (1) {
        int ret = poll(pfds, (fd_rfs >= 0) ? 2 : 1, 5000);
        if (ret == 0 && !pdp_retried) {
            send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_DEFINE_PDP, IPC_TYPE_SET, &def_pdp, sizeof(def_pdp));
            sleep(1);
            send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));
            pdp_retried = 1;
            continue;
        }
        if (ret > 0 && (pfds[0].revents & POLLIN)) {
            ssize_t n = read(fd_ipc, rx_buf, sizeof(rx_buf));
            if (n >= (ssize_t)sizeof(struct ipc_rx_hdr)) {
                struct ipc_rx_hdr *h = (struct ipc_rx_hdr *)rx_buf;
                print_hex("[RX]", rx_buf, n);
                printf("     -> len=%u seq=%u ack=%u main=0x%02X sub=0x%02X type=0x%02X\n",
                       h->len, h->msg_seq, h->ack_seq, h->main_cmd, h->sub_cmd, h->cmd_type);
                fflush(stdout);

                if (h->main_cmd == IPC_GROUP_GPRS && h->sub_cmd == IPC_GPRS_IP_CONFIG &&
                    n >= (ssize_t)(sizeof(struct ipc_rx_hdr) + sizeof(struct ipc_gprs_ip_config_noti))) {
                    struct ipc_gprs_ip_config_noti *ipcfg =
                        (struct ipc_gprs_ip_config_noti *)(rx_buf + sizeof(struct ipc_rx_hdr));
                    configure_network(ipcfg);
                } else if (h->main_cmd == IPC_GROUP_NET && h->sub_cmd == IPC_NET_REGIST) {
                    send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_DEFINE_PDP, IPC_TYPE_SET, &def_pdp, sizeof(def_pdp));
                    sleep(1);
                    send_ipc(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));
                }
            }
        }
        if (fd_rfs >= 0 && (pfds[1].revents & POLLIN)) {
            read(fd_rfs, rfs_buf, sizeof(rfs_buf));
        }
    }

    close(fd_ipc);
    if (fd_rfs >= 0) close(fd_rfs);
    return 0;
}
