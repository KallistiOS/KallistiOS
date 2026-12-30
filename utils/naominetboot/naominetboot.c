/* KallistiOS ##version##

   naomibintool.c
   Copyright (C) 2020, 2025, 2026 Lawrence Sebald

*/

/* Functionality adapted from the Triforce Netfirm Toolbox, which was put into
   the public domain by debugmode.

   This program only implements the bare minimum functionality to upload a
   program to a NAOMI NetDIMM and doesn't try to do any more than that. */

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/signal.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#define inet_pton InetPton
#endif

#define NETDIMM_PORT 10703

/* This function is taken (with minor modifications) from:
   KallistiOS ##version##

   kernel/net/net_crc.c
   Copyright (C) 2009, 2010, 2012 Lawrence Sebald

*/
uint32_t crc32le(uint32_t crc, const uint8_t *data, int size) {
    int i;
    uint32_t rv = ~crc;

    for(i = 0; i < size; ++i) {
        rv ^= data[i];
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
        rv = (0xEDB88320 & (-(rv & 1))) ^ (rv >> 1);
    }

    return ~rv;
}

struct netdimm_cmd {
    uint16_t payload_len; /* Little-endian */
    uint8_t flags;
    uint8_t cmd;
    uint8_t data[];
};

/* List of packet types from triforcetools. Most of these are not used here, but
   are included for completeness with what's in triforcetools. */
#define CMD_DIMM_WRITE      0x04
#define CMD_DIMM_READ       0x05
#define CMD_HOST_SET_MODE   0x07
#define CMD_DIMM_SET_MODE   0x08
#define CMD_HOST_RESTART    0x0A
#define CMD_HOST_PEEK4      0x0F
#define CMD_HOST_PEEK16     0x10
#define CMD_HOST_POKE4      0x11
#define CMD_SET_TIME_LIMIT  0x17
#define CMD_DIMM_GET_INFO   0x18
#define CMD_DIMM_SET_INFO   0x19
#define CMD_FIRM_GET_INFO   0x1E
#define CMD_MEDIA_SET_FMT   0x21
#define CMD_MEDIA_SET_INFO  0x25
#define CMD_SET_KEY         0x7F
#define CMD_CTRL_READ       0xF2

static uint8_t cmdbuf[22];
static struct netdimm_cmd *cmd = (struct netdimm_cmd *)cmdbuf;
static uint8_t databuf[0x8000];

#if defined(WORDS_BIGENDIAN) || defined(__BIG_ENDIAN__)
#define LE16(x) (((x >> 8) & 0xFF) | ((x & 0xFF) << 8))
#else
#define LE16(x) x
#endif

ssize_t send_restart_cmd(int s) {
    cmd->payload_len = 0;
    cmd->flags = 0;
    cmd->cmd = CMD_HOST_RESTART;

    return send(s, cmdbuf, 4, 0);
}

ssize_t send_prog_info(int s, uint32_t crc, uint32_t len) {
    cmd->payload_len = LE16(12);
    cmd->flags = 0;
    cmd->cmd = CMD_DIMM_SET_INFO;
    cmd->data[0] = (uint8_t)(crc & 0xFF);
    cmd->data[1] = (uint8_t)((crc >> 8) & 0xFF);
    cmd->data[2] = (uint8_t)((crc >> 16) & 0xFF);
    cmd->data[3] = (uint8_t)((crc >> 24) & 0xFF);
    cmd->data[4] = (uint8_t)(len & 0xFF);
    cmd->data[5] = (uint8_t)((len >> 8) & 0xFF);
    cmd->data[6] = (uint8_t)((len >> 16) & 0xFF);
    cmd->data[7] = (uint8_t)((len >> 24) & 0xFF);
    cmd->data[8] = cmd->data[9] = cmd->data[10] = cmd->data[11] = 0;

    return send(s, cmdbuf, 16, 0);
}

ssize_t set_key(int s, const uint8_t key[8]) {
    cmd->payload_len = LE16(8);
    cmd->flags = 0;
    cmd->cmd = CMD_SET_KEY;
    memcpy(cmd->data, key, 8);

    return send(s, cmdbuf, 12, 0);
}

ssize_t set_null_key(int s) {
    uint8_t key[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    return set_key(s, key);
}

ssize_t upload_data(int s, uint32_t addr, uint32_t len, const uint8_t data[]) {
    cmd->payload_len = LE16(10);
    cmd->flags = 0x80;
    cmd->cmd = CMD_DIMM_WRITE;

    len += 0x0A;

    cmd->data[0] = cmd->data[1] = cmd->data[2] = cmd->data[3] = 0;
    cmd->data[4] = (uint8_t)(addr & 0xFF);
    cmd->data[5] = (uint8_t)((addr >> 8) & 0xFF);
    cmd->data[6] = (uint8_t)((addr >> 16) & 0xFF);
    cmd->data[7] = (uint8_t)((addr >> 24) & 0xFF);
    cmd->data[8] = cmd->data[9] = 0;

    if(send(s, cmdbuf, 14, 0) < 14) {
        perror("Upload Failed");
    }

    return send(s, data, len - 0x0A, 0);
}

ssize_t finalize_upload(int s, uint32_t addr) {
    cmd->payload_len = LE16(18);
    cmd->flags = 0x81;
    cmd->cmd = CMD_DIMM_WRITE;

    cmd->data[0] = 0x12;
    cmd->data[1] = 0;
    cmd->data[2] = 0x81;
    cmd->data[3] = 0x04;
    cmd->data[0] = cmd->data[1] = cmd->data[2] = cmd->data[3] = 0;
    cmd->data[4] = (uint8_t)(addr & 0xFF);
    cmd->data[5] = (uint8_t)((addr >> 8) & 0xFF);
    cmd->data[6] = (uint8_t)((addr >> 16) & 0xFF);
    cmd->data[7] = (uint8_t)((addr >> 24) & 0xFF);
    cmd->data[8] = cmd->data[9] = 0;
    /* ???? */
    cmd->data[10] = '1';
    cmd->data[11] = '2';
    cmd->data[12] = '3';
    cmd->data[13] = '4';
    cmd->data[14] = '5';
    cmd->data[15] = '6';
    cmd->data[16] = '7';
    cmd->data[17] = '8';

    return send(s, cmdbuf, 22, 0);
}

ssize_t set_time_limit(int s, uint32_t limit) {
    cmd->payload_len = LE16(4);
    cmd->flags = 0;
    cmd->cmd = CMD_SET_KEY;
    cmd->data[0] = (uint8_t)(limit & 0xFF);
    cmd->data[1] = (uint8_t)((limit >> 8) & 0xFF);
    cmd->data[2] = (uint8_t)((limit >> 16) & 0xFF);
    cmd->data[3] = (uint8_t)((limit >> 24) & 0xFF);

    return send(s, cmdbuf, 8, 0);
}

ssize_t set_host_mode(int s, uint8_t v_and, uint8_t v_or) {
    cmd->payload_len = LE16(4);
    cmd->flags = 0;
    cmd->cmd = CMD_HOST_SET_MODE;
    cmd->data[0] = (uint8_t)(v_or);
    cmd->data[1] = (uint8_t)(v_and);
    cmd->data[2] = cmd->data[3] = 0;

    if(send(s, cmdbuf, 8, 0) != 8) {
        perror("set host mode");
        return -1;
    }

    if(recv(s, cmdbuf, 8, 0) != 8) {
        perror("set host mode");
        return -1;
    }

#ifdef DEBUG
    printf("Set Host Mode: %02x %02x %02x %02x %02x %02x %02x %02x\n",
           cmdbuf[0], cmdbuf[1], cmdbuf[2], cmdbuf[3], cmdbuf[4], cmdbuf[5],
           cmdbuf[6], cmdbuf[7]);
#endif

    return 8;
}

int connect_and_send(struct sockaddr_in *a, const char *fn, int ka) {
    FILE *fp;
    int s;
    uint32_t crc = 0, size = 0, addr = 0, crc2 = 0;

    if(!(fp = fopen(fn, "rb"))) {
        perror("Error opening file");
        return -1;
    }

#ifndef _WIN32
    if((s = socket(PF_INET, SOCK_STREAM, IPPROTO_TCP)) < 0) {
        perror("Create socket");
        fclose(fp);
        return -2;
    }
#else
    WSADATA wsaData;

    WSAStartup(MAKEWORD(2, 2), &wsaData);
    s = socket(PF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(s == INVALID_SOCKET) {
        fprintf(stderr, "Error creating socket: %ld\n", WSAGetLastError());
        fclose(fp);
        return -2;
    }
#endif

    if(connect(s, (struct sockaddr *)a, sizeof(struct sockaddr_in)) < 0) {
        perror("Connect socket");
        close(s);
        fclose(fp);
        return -3;
    }

    if(set_host_mode(s, 0, 1) < 0) {
        fprintf(stderr, "Error setting host mode\n");
        close(s);
        fclose(fp);
        return -4;
    }

    if(set_null_key(s) < 0) {
        fprintf(stderr, "Error setting null key\n");
        close(s);
        fclose(fp);
        return -5;
    }

    /* Send file */
    while(!feof(fp)) {
        size = fread(databuf, 1, 0x8000, fp);
        if(size != 0) {
            printf("%08x\n", addr);
            if(upload_data(s, addr, size, databuf) < 0) {
                fprintf(stderr, "Error uploading data\n");
                close(s);
                fclose(fp);
                return -6;
            }

            crc = crc32le(crc, databuf, size);

            addr += size;
        }
    }

    printf("%08x\n", addr);
    fclose(fp);
    crc = ~crc;

    if(finalize_upload(s, addr) < 0) {
        fprintf(stderr, "Error finalizing upload\n");
        close(s);
        return -7;
    }

    if(send_prog_info(s, crc, addr) < 0) {
        fprintf(stderr, "Error sending program information\n");
        close(s);
        return -8;
    }

    if(send_restart_cmd(s) < 0) {
        fprintf(stderr, "Error sending restart command\n");
        close(s);
        return -9;
    }

    if(set_time_limit(s, 10 * 60 * 1000) < 0) {
        fprintf(stderr, "Error setting time limit\n");
        close(s);
        return -10;
    }

    printf("Entering Keep Alive Loop. CTRL + C will end the program.\n");
    /* If the keep alive flag is set, send a packet to the NetDIMM every few
       seconds to keep it awake without a security PIC. */
    if(ka) {
        sleep(20);
        for(;;) {
            set_time_limit(s, 10 * 60 * 1000);
            sleep(5);
        }
    }

    close(s);
    return 0;
}

void usage(const char *progname) {
    printf("Usage: %s -t ip -x prog\n\n", progname);
    printf("Arguments:\n"
           "  -t ip    - Specify the IP of the NAOMI.\n"
           "  -x prog  - Load and execute the NAOMI rom file 'prog'.\n"
           "  -a       - Attempt to keep the NAOMI awake without a PIC.\n");
}

int main(int argc, char *argv[]) {
    int c;
    struct sockaddr_in naomi_addr;
    char *progfn = NULL;
    int keepalive = 0;

#ifndef _WIN32
    struct sigaction sa;

    memset(&sa, 0, sizeof(struct sigaction));
    sigemptyset(&sa.sa_mask);

    /* Ignore SIGPIPEs */
    sa.sa_handler = SIG_IGN;

    if(sigaction(SIGPIPE, &sa, NULL) == -1) {
        perror("sigaction");
        exit(EXIT_FAILURE);
    }
#endif

    memset(&naomi_addr, 0, sizeof(struct sockaddr_in));

    if(argc < 5) {
        usage(argv[0]);
        exit(EXIT_FAILURE);
    }
   
    /* Parse arguments. */
    while((c = getopt(argc, argv, ":t:x:a")) != -1) {
        switch(c) {
            case 't':
                if(inet_pton(AF_INET, optarg, &naomi_addr.sin_addr) != 1) {
                    fprintf(stderr, "Invalid IP address specified.\n");
                    goto err;
                }

                naomi_addr.sin_family = AF_INET;
                naomi_addr.sin_port = htons(NETDIMM_PORT);
                break;

            case 'x':
                if(progfn) {
                    fprintf(stderr, "Ignoring duplicate -x argument.\n");
                    break;
                }

                if(!(progfn = strdup(optarg))) {
                    perror("strdup");
                    goto err;
                }
                break;

            case 'a':
                keepalive = 1;
                break;

            case '?':
                fprintf(stderr, "Unrecognized option: '-%c'\n", optopt);
                goto err;

            case ':':
                fprintf(stderr, "Option -%c requires an argument\n", optopt);
                goto err;
        }
    }

    /* Make sure we got all the requisite arguments */
    if(!naomi_addr.sin_family) {
        fprintf(stderr, "You must specify the IP address of the NAOMI.\n");
        goto err;
    }
    else if(!progfn) {
        fprintf(stderr, "You must specify a binary to upload.\n");
        goto err;
    }

    c = connect_and_send(&naomi_addr, progfn, keepalive);
    free(progfn);
    return c < 0 ? EXIT_FAILURE: 0;

err:
    if(progfn)
        free(progfn);

    return EXIT_FAILURE;
}
