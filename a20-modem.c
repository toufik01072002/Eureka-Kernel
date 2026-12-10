#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>

/* Protocole Samsung IPC v5 (SIPC5) - Exynos / Shannon 310 */
#define SIPC5_START_BYTE      0x7F
#define SIPC5_CONFIG_EXT      0x00

struct __attribute__((packed)) sipc5_hdr {
    uint8_t  start;       /* 0x7F */
    uint8_t  config;      /* 0x00 (standard frame) */
    uint16_t len;         /* Longueur totale de la trame (header + payload) */
    uint8_t  msg_seq;     /* Numéro de séquence */
    uint8_t  ack_seq;     /* Acquittement */
    uint8_t  main_cmd;    /* Groupe de commande */
    uint8_t  sub_cmd;     /* Sous-commande */
    uint8_t  cmd_type;    /* Type (EXEC=1, GET=2, SET=3, CFRM=4, EVENT=5) */
};

/* Groupes et commandes IPC */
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
#define IPC_TYPE_INDI         0x01
#define IPC_TYPE_RESP         0x02
#define IPC_TYPE_NOTI         0x03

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
    uint8_t enable;     /* 1 = activer, 0 = désactiver */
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

static int send_sipc5(int fd, uint8_t main_cmd, uint8_t sub_cmd, uint8_t cmd_type,
                      const void *payload, size_t payload_len)
{
    size_t total_len = sizeof(struct sipc5_hdr) + payload_len;
    uint8_t *buf = calloc(1, total_len);
    if (!buf) return -1;

    struct sipc5_hdr *hdr = (struct sipc5_hdr *)buf;
    hdr->start    = SIPC5_START_BYTE;
    hdr->config   = SIPC5_CONFIG_EXT;
    hdr->len      = (uint16_t)total_len;
    hdr->msg_seq  = seq_id++;
    hdr->ack_seq  = 0;
    hdr->main_cmd = main_cmd;
    hdr->sub_cmd  = sub_cmd;
    hdr->cmd_type = cmd_type;

    if (payload && payload_len > 0) {
        memcpy(buf + sizeof(struct sipc5_hdr), payload, payload_len);
    }

    printf("[TX] main=0x%02X sub=0x%02X type=0x%02X len=%zu\n",
           main_cmd, sub_cmd, cmd_type, total_len);
    ssize_t w = write(fd, buf, total_len);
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
}

int main(int argc, char **argv)
{
    const char *apn = (argc > 1) ? argv[1] : "djezzy.internet";
    int fd_ipc = open("/dev/umts_ipc0", O_RDWR | O_NOCTTY);
    if (fd_ipc < 0) {
        perror("Erreur ouverture /dev/umts_ipc0");
        return 1;
    }

    /* Garder umts_rfs0 ouvert en arrière-plan pour éviter un blocage EFS du modem */
    int fd_rfs = open("/dev/umts_rfs0", O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd_rfs < 0) {
        perror("Attention: /dev/umts_rfs0 non ouvert");
    }

    printf("=== Démarrage connexion 4G Exynos 7884 (APN: %s) ===\n", apn);

    /* 1. Passage radio en mode NORMAL (sortie mode avion) */
    struct ipc_pwr_phone_state_set pwr = { .state = 0x0202 };
    send_sipc5(fd_ipc, IPC_GROUP_PWR, IPC_PWR_PHONE_STATE, IPC_TYPE_EXEC, &pwr, sizeof(pwr));
    sleep(3);

    /* 2. Définition du contexte PDP (CID 1 = djezzy.internet) */
    struct ipc_gprs_define_pdp_set def_pdp;
    memset(&def_pdp, 0, sizeof(def_pdp));
    def_pdp.enable = 1;
    def_pdp.cid    = 1;
    def_pdp.magic  = 0x02;
    strncpy(def_pdp.apn, apn, sizeof(def_pdp.apn) - 1);
    send_sipc5(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_DEFINE_PDP, IPC_TYPE_SET, &def_pdp, sizeof(def_pdp));
    sleep(2);

    /* 3. Activation de la session Data (CID 1) */
    struct ipc_gprs_pdp_context_set act_pdp;
    memset(&act_pdp, 0, sizeof(act_pdp));
    act_pdp.enable    = 1;
    act_pdp.cid       = 1;
    act_pdp.magic1    = 0x13;
    act_pdp.auth_type = 0;
    send_sipc5(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));

    /* 4. Boucle d'écoute des trames entrantes et maintien de la session */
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
            /* Relance activation PDP si le réseau vient juste d'accrocher la 4G */
            send_sipc5(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));
            pdp_retried = 1;
            continue;
        }
        if (ret > 0 && (pfds[0].revents & POLLIN)) {
            ssize_t n = read(fd_ipc, rx_buf, sizeof(rx_buf));
            if (n >= (ssize_t)sizeof(struct sipc5_hdr)) {
                struct sipc5_hdr *h = (struct sipc5_hdr *)rx_buf;
                printf("[RX] main=0x%02X sub=0x%02X type=0x%02X len=%u\n",
                       h->main_cmd, h->sub_cmd, h->cmd_type, h->len);

                if (h->main_cmd == IPC_GROUP_GPRS && h->sub_cmd == IPC_GPRS_IP_CONFIG &&
                    n >= (ssize_t)(sizeof(struct sipc5_hdr) + sizeof(struct ipc_gprs_ip_config_noti))) {
                    struct ipc_gprs_ip_config_noti *ipcfg =
                        (struct ipc_gprs_ip_config_noti *)(rx_buf + sizeof(struct sipc5_hdr));
                    configure_network(ipcfg);
                } else if (h->main_cmd == IPC_GROUP_NET && h->sub_cmd == IPC_NET_REGIST) {
                    /* Dès que le modem s'enregistre sur Djezzy, redemander le contexte PDP */
                    send_sipc5(fd_ipc, IPC_GROUP_GPRS, IPC_GPRS_PDP_CONTEXT, IPC_TYPE_SET, &act_pdp, sizeof(act_pdp));
                }
            }
        }
        if (fd_rfs >= 0 && (pfds[1].revents & POLLIN)) {
            /* Vider le buffer RFS pour que le pilote noyau ne bloque pas */
            read(fd_rfs, rfs_buf, sizeof(rfs_buf));
        }
    }

    close(fd_ipc);
    if (fd_rfs >= 0) close(fd_rfs);
    return 0;
}
