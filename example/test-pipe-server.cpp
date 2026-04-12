// relay_server_pipeevent2.c
// receiver connects first, sender connects second
// sender socket -> pipeevent(sender).input
// move sender.input -> receiver.output (splice pipe->pipe)
// flush receiver.output -> receiver socket (pipeevent controls EV_WRITE backpressure)
//
// HAProxy Protocol v2 support with send-proxy-v2-ssl-cn parsing
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "e4pipe/pipeevent.h"

#include <event2/event.h>
#include <event2/listener.h>

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ============================================================================
// HAProxy Protocol v2 definitions
// ============================================================================

// Signature: 12 bytes
static const uint8_t PROXY_V2_SIG[12] = {
    0x0D, 0x0A, 0x0D, 0x0A, 0x00, 0x0D,
    0x0A, 0x51, 0x55, 0x49, 0x54, 0x0A
};

// Command (high nibble of ver_cmd)
#define PROXY_V2_CMD_LOCAL  0x00
#define PROXY_V2_CMD_PROXY  0x01

// Address family (high nibble of fam_proto)
#define PROXY_V2_AF_UNSPEC  0x00
#define PROXY_V2_AF_INET    0x10
#define PROXY_V2_AF_INET6   0x20
#define PROXY_V2_AF_UNIX    0x30

// Protocol (low nibble of fam_proto)
#define PROXY_V2_PROTO_UNSPEC  0x00
#define PROXY_V2_PROTO_STREAM  0x01
#define PROXY_V2_PROTO_DGRAM   0x02

// TLV types
#define PP2_TYPE_ALPN           0x01
#define PP2_TYPE_AUTHORITY      0x02
#define PP2_TYPE_CRC32C         0x03
#define PP2_TYPE_NOOP           0x04
#define PP2_TYPE_UNIQUE_ID      0x05
#define PP2_TYPE_SSL            0x20
#define PP2_TYPE_NETNS          0x30

// SSL sub-TLV types
#define PP2_SUBTYPE_SSL_VERSION 0x21
#define PP2_SUBTYPE_SSL_CN      0x22
#define PP2_SUBTYPE_SSL_CIPHER  0x23
#define PP2_SUBTYPE_SSL_SIG_ALG 0x24
#define PP2_SUBTYPE_SSL_KEY_ALG 0x25

// SSL client flags (pp2_tlv_ssl.client)
#define PP2_CLIENT_SSL          0x01
#define PP2_CLIENT_CERT_CONN    0x02
#define PP2_CLIENT_CERT_SESS    0x04

#pragma pack(push, 1)
struct proxy_hdr_v2 {
    uint8_t  sig[12];
    uint8_t  ver_cmd;
    uint8_t  fam_proto;
    uint16_t len;        // network byte order
};

struct proxy_addr_ipv4 {
    uint32_t src_addr;
    uint32_t dst_addr;
    uint16_t src_port;
    uint16_t dst_port;
};

struct proxy_addr_ipv6 {
    uint8_t  src_addr[16];
    uint8_t  dst_addr[16];
    uint16_t src_port;
    uint16_t dst_port;
};

struct pp2_tlv {
    uint8_t  type;
    uint16_t len;        // network byte order
    // value follows
};

struct pp2_tlv_ssl {
    uint8_t  client;
    uint32_t verify;     // network byte order
    // sub-TLVs follow
};
#pragma pack(pop)

struct proxy_info {
    bool     valid;
    bool     is_local;   // LOCAL command (health check)
    int      version;    // 1 or 2
    
    int      family;     // AF_INET, AF_INET6, AF_UNIX, or 0
    int      protocol;   // IPPROTO_TCP, IPPROTO_UDP, or 0
    
    char     src_addr[INET6_ADDRSTRLEN];
    char     dst_addr[INET6_ADDRSTRLEN];
    uint16_t src_port;
    uint16_t dst_port;
    
    // TLV data
    char     alpn[256];
    char     authority[256];
    char     unique_id[256];
    
    // SSL info
    bool     ssl_present;
    uint8_t  ssl_client_flags;
    uint32_t ssl_verify;
    char     ssl_version[64];
    char     ssl_cn[256];
    char     ssl_cipher[128];
    char     ssl_sig_alg[64];
    char     ssl_key_alg[64];
};

static void parse_ssl_tlvs(const uint8_t *data, size_t len, struct proxy_info *info)
{
    if (len < sizeof(struct pp2_tlv_ssl))
        return;
    
    const struct pp2_tlv_ssl *ssl = (const struct pp2_tlv_ssl *)data;
    info->ssl_client_flags = ssl->client;
    info->ssl_verify = ntohl(ssl->verify);
    
    size_t offset = sizeof(struct pp2_tlv_ssl);
    while (offset + sizeof(struct pp2_tlv) <= len) {
        const struct pp2_tlv *tlv = (const struct pp2_tlv *)(data + offset);
        uint16_t tlv_len = ntohs(tlv->len);
        
        if (offset + sizeof(struct pp2_tlv) + tlv_len > len)
            break;
        
        const uint8_t *val = data + offset + sizeof(struct pp2_tlv);
        
        switch (tlv->type) {
        case PP2_SUBTYPE_SSL_VERSION:
            if (tlv_len < sizeof(info->ssl_version)) {
                memcpy(info->ssl_version, val, tlv_len);
                info->ssl_version[tlv_len] = '\0';
            }
            break;
        case PP2_SUBTYPE_SSL_CN:
            if (tlv_len < sizeof(info->ssl_cn)) {
                memcpy(info->ssl_cn, val, tlv_len);
                info->ssl_cn[tlv_len] = '\0';
            }
            break;
        case PP2_SUBTYPE_SSL_CIPHER:
            if (tlv_len < sizeof(info->ssl_cipher)) {
                memcpy(info->ssl_cipher, val, tlv_len);
                info->ssl_cipher[tlv_len] = '\0';
            }
            break;
        case PP2_SUBTYPE_SSL_SIG_ALG:
            if (tlv_len < sizeof(info->ssl_sig_alg)) {
                memcpy(info->ssl_sig_alg, val, tlv_len);
                info->ssl_sig_alg[tlv_len] = '\0';
            }
            break;
        case PP2_SUBTYPE_SSL_KEY_ALG:
            if (tlv_len < sizeof(info->ssl_key_alg)) {
                memcpy(info->ssl_key_alg, val, tlv_len);
                info->ssl_key_alg[tlv_len] = '\0';
            }
            break;
        }
        
        offset += sizeof(struct pp2_tlv) + tlv_len;
    }
}

static void parse_tlvs(const uint8_t *data, size_t len, struct proxy_info *info)
{
    size_t offset = 0;
    while (offset + sizeof(struct pp2_tlv) <= len) {
        const struct pp2_tlv *tlv = (const struct pp2_tlv *)(data + offset);
        uint16_t tlv_len = ntohs(tlv->len);
        
        if (offset + sizeof(struct pp2_tlv) + tlv_len > len)
            break;
        
        const uint8_t *val = data + offset + sizeof(struct pp2_tlv);
        
        switch (tlv->type) {
        case PP2_TYPE_ALPN:
            if (tlv_len < sizeof(info->alpn)) {
                memcpy(info->alpn, val, tlv_len);
                info->alpn[tlv_len] = '\0';
            }
            break;
        case PP2_TYPE_AUTHORITY:
            if (tlv_len < sizeof(info->authority)) {
                memcpy(info->authority, val, tlv_len);
                info->authority[tlv_len] = '\0';
            }
            break;
        case PP2_TYPE_UNIQUE_ID:
            if (tlv_len < sizeof(info->unique_id)) {
                memcpy(info->unique_id, val, tlv_len);
                info->unique_id[tlv_len] = '\0';
            }
            break;
        case PP2_TYPE_SSL:
            info->ssl_present = true;
            parse_ssl_tlvs(val, tlv_len, info);
            break;
        }
        
        offset += sizeof(struct pp2_tlv) + tlv_len;
    }
}

// Returns number of bytes consumed, or -1 on error, or 0 if need more data
static ssize_t parse_proxy_v2(const uint8_t *buf, size_t len, struct proxy_info *info)
{
    memset(info, 0, sizeof(*info));
    
    // Need at least header
    if (len < sizeof(struct proxy_hdr_v2))
        return 0;
    
    const struct proxy_hdr_v2 *hdr = (const struct proxy_hdr_v2 *)buf;
    
    // Check signature
    if (memcmp(hdr->sig, PROXY_V2_SIG, 12) != 0)
        return -1;
    
    // Check version (must be 2)
    if ((hdr->ver_cmd >> 4) != 2)
        return -1;
    
    uint8_t cmd = hdr->ver_cmd & 0x0F;
    uint16_t addr_len = ntohs(hdr->len);
    
    size_t total = sizeof(struct proxy_hdr_v2) + addr_len;
    if (len < total)
        return 0;  // need more data
    
    info->valid = true;
    info->version = 2;
    
    if (cmd == PROXY_V2_CMD_LOCAL) {
        info->is_local = true;
        return (ssize_t)total;
    }
    
    // PROXY command
    uint8_t fam = hdr->fam_proto >> 4;
    uint8_t proto = hdr->fam_proto & 0x0F;
    
    info->protocol = (proto == PROXY_V2_PROTO_STREAM) ? IPPROTO_TCP :
                     (proto == PROXY_V2_PROTO_DGRAM)  ? IPPROTO_UDP : 0;
    
    const uint8_t *addr_data = buf + sizeof(struct proxy_hdr_v2);
    size_t addr_size = 0;
    
    if (fam == (PROXY_V2_AF_INET >> 4)) {
        info->family = AF_INET;
        addr_size = sizeof(struct proxy_addr_ipv4);
        if (addr_len >= addr_size) {
            const struct proxy_addr_ipv4 *a = (const struct proxy_addr_ipv4 *)addr_data;
            struct in_addr src, dst;
            src.s_addr = a->src_addr;
            dst.s_addr = a->dst_addr;
            inet_ntop(AF_INET, &src, info->src_addr, sizeof(info->src_addr));
            inet_ntop(AF_INET, &dst, info->dst_addr, sizeof(info->dst_addr));
            info->src_port = ntohs(a->src_port);
            info->dst_port = ntohs(a->dst_port);
        }
    } else if (fam == (PROXY_V2_AF_INET6 >> 4)) {
        info->family = AF_INET6;
        addr_size = sizeof(struct proxy_addr_ipv6);
        if (addr_len >= addr_size) {
            const struct proxy_addr_ipv6 *a = (const struct proxy_addr_ipv6 *)addr_data;
            inet_ntop(AF_INET6, a->src_addr, info->src_addr, sizeof(info->src_addr));
            inet_ntop(AF_INET6, a->dst_addr, info->dst_addr, sizeof(info->dst_addr));
            info->src_port = ntohs(a->src_port);
            info->dst_port = ntohs(a->dst_port);
        }
    }
    
    // Parse TLVs if present
    if (addr_len > addr_size) {
        parse_tlvs(addr_data + addr_size, addr_len - addr_size, info);
    }
    
    return (ssize_t)total;
}

static void print_proxy_info(const struct proxy_info *info)
{
    fprintf(stderr, "=== PROXY Protocol v%d ===\n", info->version);
    
    if (!info->valid) {
        fprintf(stderr, "  Invalid or no PROXY header\n");
        return;
    }
    
    if (info->is_local) {
        fprintf(stderr, "  Command: LOCAL/UNKNOWN\n");
        return;
    }
    
    fprintf(stderr, "  Command: PROXY\n");
    
    const char *fam_str = (info->family == AF_INET)  ? "IPv4" :
                          (info->family == AF_INET6) ? "IPv6" :
                          (info->family == AF_UNIX)  ? "UNIX" : "UNSPEC";
    const char *proto_str = (info->protocol == IPPROTO_TCP) ? "TCP" :
                            (info->protocol == IPPROTO_UDP) ? "UDP" : "UNSPEC";
    
    fprintf(stderr, "  Family: %s, Protocol: %s\n", fam_str, proto_str);
    fprintf(stderr, "  Source: %s:%u\n", info->src_addr, info->src_port);
    fprintf(stderr, "  Dest:   %s:%u\n", info->dst_addr, info->dst_port);
    
    if (info->alpn[0])
        fprintf(stderr, "  ALPN: %s\n", info->alpn);
    if (info->authority[0])
        fprintf(stderr, "  Authority: %s\n", info->authority);
    if (info->unique_id[0])
        fprintf(stderr, "  Unique ID: %s\n", info->unique_id);
    
    if (info->ssl_present) {
        fprintf(stderr, "  SSL:\n");
        fprintf(stderr, "    Client flags: 0x%02X", info->ssl_client_flags);
        if (info->ssl_client_flags & PP2_CLIENT_SSL)
            fprintf(stderr, " [SSL]");
        if (info->ssl_client_flags & PP2_CLIENT_CERT_CONN)
            fprintf(stderr, " [CERT_CONN]");
        if (info->ssl_client_flags & PP2_CLIENT_CERT_SESS)
            fprintf(stderr, " [CERT_SESS]");
        fprintf(stderr, "\n");
        fprintf(stderr, "    Verify: %u\n", info->ssl_verify);
        if (info->ssl_version[0])
            fprintf(stderr, "    Version: %s\n", info->ssl_version);
        if (info->ssl_cn[0])
            fprintf(stderr, "    CN: %s\n", info->ssl_cn);
        if (info->ssl_cipher[0])
            fprintf(stderr, "    Cipher: %s\n", info->ssl_cipher);
        if (info->ssl_sig_alg[0])
            fprintf(stderr, "    Sig Alg: %s\n", info->ssl_sig_alg);
        if (info->ssl_key_alg[0])
            fprintf(stderr, "    Key Alg: %s\n", info->ssl_key_alg);
    }
    
    fprintf(stderr, "=========================\n");
}

// Read and parse PROXY v1 header from buffer
// Format: "PROXY TCP4 src_addr dst_addr src_port dst_port\r\n"
//     or: "PROXY TCP6 src_addr dst_addr src_port dst_port\r\n"
//     or: "PROXY UNKNOWN\r\n"
static ssize_t parse_proxy_v1(const uint8_t *buf, size_t len, struct proxy_info *info)
{
    memset(info, 0, sizeof(*info));
    
    // Find \r\n
    const uint8_t *end = (const uint8_t *)memmem(buf, len, "\r\n", 2);
    if (!end)
        return 0;  // need more data
    
    size_t line_len = end - buf;
    if (line_len > 107)  // max v1 header is 107 bytes (excluding \r\n)
        return -1;
    
    char line[128];
    memcpy(line, buf, line_len);
    line[line_len] = '\0';
    
    // Parse: PROXY family src_addr dst_addr src_port dst_port
    char proto[16], src_addr[64], dst_addr[64];
    int src_port, dst_port;
    
    if (strncmp(line, "PROXY ", 6) != 0)
        return -1;
    
    // PROXY UNKNOWN case
    if (strncmp(line + 6, "UNKNOWN", 7) == 0) {
        info->valid = true;
        info->version = 1;
        info->is_local = true;  // treat as local/unknown
        return (ssize_t)(line_len + 2);
    }
    
    int n = sscanf(line, "PROXY %15s %63s %63s %d %d",
                   proto, src_addr, dst_addr, &src_port, &dst_port);
    if (n != 5)
        return -1;
    
    info->valid = true;
    info->version = 1;
    
    if (strcmp(proto, "TCP4") == 0) {
        info->family = AF_INET;
        info->protocol = IPPROTO_TCP;
    } else if (strcmp(proto, "TCP6") == 0) {
        info->family = AF_INET6;
        info->protocol = IPPROTO_TCP;
    } else if (strcmp(proto, "UDP4") == 0) {
        info->family = AF_INET;
        info->protocol = IPPROTO_UDP;
    } else if (strcmp(proto, "UDP6") == 0) {
        info->family = AF_INET6;
        info->protocol = IPPROTO_UDP;
    } else {
        info->is_local = true;  // unknown protocol
        return (ssize_t)(line_len + 2);
    }
    
    strncpy(info->src_addr, src_addr, sizeof(info->src_addr) - 1);
    strncpy(info->dst_addr, dst_addr, sizeof(info->dst_addr) - 1);
    info->src_port = (uint16_t)src_port;
    info->dst_port = (uint16_t)dst_port;
    
    return (ssize_t)(line_len + 2);
}

// Read and parse PROXY header from socket (v1 or v2, auto-detect)
static bool read_proxy_header(int fd, struct proxy_info *info)
{
    uint8_t buf[536];  // max PROXY v2 header size
    memset(info, 0, sizeof(*info));
    
    // Peek first 16 bytes to detect version
    ssize_t n = recv(fd, buf, 16, MSG_PEEK);
    if (n < 6) {
        // Not enough data
        return false;
    }
    
    // Check for PROXY v2 signature (12 bytes)
    if (n >= 12 && memcmp(buf, PROXY_V2_SIG, 12) == 0) {
        // PROXY Protocol v2
        if (n < (ssize_t)sizeof(struct proxy_hdr_v2))
            return false;
        
        const struct proxy_hdr_v2 *hdr = (const struct proxy_hdr_v2 *)buf;
        size_t total = sizeof(struct proxy_hdr_v2) + ntohs(hdr->len);
        if (total > sizeof(buf))
            total = sizeof(buf);
        
        // Read full header
        n = recv(fd, buf, total, 0);
        if (n < (ssize_t)total)
            return false;
        
        ssize_t parsed = parse_proxy_v2(buf, (size_t)n, info);
        return parsed > 0;
    }
    
    // Check for PROXY v1 ("PROXY " prefix)
    if (memcmp(buf, "PROXY ", 6) == 0) {
        // PROXY Protocol v1 - need to read until \r\n
        // Max v1 header is 107 bytes + \r\n = 109 bytes
        n = recv(fd, buf, 109, MSG_PEEK);
        if (n < 8)
            return false;
        
        // Find \r\n
        const uint8_t *end = (const uint8_t *)memmem(buf, (size_t)n, "\r\n", 2);
        if (!end)
            return false;  // incomplete header
        
        size_t header_len = (end - buf) + 2;
        
        // Actually consume the header
        n = recv(fd, buf, header_len, 0);
        if (n < (ssize_t)header_len)
            return false;
        
        ssize_t parsed = parse_proxy_v1(buf, (size_t)n, info);
        return parsed > 0;
    }
    
    // Not a PROXY header
    return false;
}

struct st
{
    struct event_base *base;
    struct pipeevent *receiver;
    struct pipeevent *sender;

    int sender_eof;

    size_t hi;
    size_t lo;
};

static void pump(struct st *s);

static void reset_session(struct st *s, const char *why)
{
    size_t in_len = s->sender ? 
        infinitypipe_get_length(pipeevent_get_input(s->sender)) : 0;
    size_t out_len = s->receiver ? 
        infinitypipe_get_length(pipeevent_get_output(s->receiver)) : 0;

    if (s->sender)
    {
        pipeevent_free(s->sender);
        s->sender = NULL;
    }
    if (s->receiver)
    {
        pipeevent_free(s->receiver);
        s->receiver = NULL;
    }
    s->sender_eof = 0;
}

/* Receiver: called when out queue becomes empty (after successful flush) */
static void receiver_writecb(struct pipeevent *pev, void *ctx)
{
    (void)pev;
    pump((struct st *)ctx);
}

static void receiver_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    (void)pev;
    struct st *s = (struct st *)ctx;
    if (what & PEV_EVENT_ERROR)
    {
        perror("receiver error");
        reset_session(s, "receiver_error");
    }
}

/* Sender: readcb called when pipeevent read socket->input */
static void sender_readcb(struct pipeevent *pev, void *ctx)
{
    (void)pev;
    pump((struct st *)ctx);
}

static void sender_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    struct st *s = (struct st *)ctx;

    if (what & PEV_EVENT_ERROR)
    {
        perror("sender error");
        reset_session(s, "sender_error");
        return;
    }

    if (what & PEV_EVENT_EOF)
    {
        s->sender_eof = 1;
        pipeevent_disable(pev, EV_READ); /* больше не читаем, будем только дренить */
        pump(s);
    }
}

static void pump(struct st *s)
{
    if (!s->sender || !s->receiver)
        return;

    for (;;)
    {
        int progress = 0;

        /* backpressure: stop reading when receiver output is too big */
        size_t out_len = infinitypipe_get_length(pipeevent_get_output(s->receiver));
        if (!s->sender_eof)
        {
            if (out_len > s->hi)
                pipeevent_disable(s->sender, EV_READ);
            else if (out_len < s->lo)
                pipeevent_enable(s->sender, EV_READ);
        }

        /* move sender.input -> receiver.output */
        for (;;)
        {
            auto in = pipeevent_get_input(s->sender);            
            auto out = pipeevent_get_output(s->receiver);
            ssize_t m = infinitypipe_move(out, in, INFINITYPIPE_MAX_SPLICE_AT_ONCE);
            if (m > 0)
            {
                progress = 1;
                pipeevent_enable(s->receiver, EV_WRITE);
                continue;
            }
            if (m < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (m == 0)
                break;
            perror("move input->output");
            reset_session(s, "move_error");
            return;
        }

        /* completion condition */
        if (s->sender_eof)
        {
            size_t in_len = infinitypipe_get_length(pipeevent_get_input(s->sender));
            size_t out_len2 = infinitypipe_get_length(pipeevent_get_output(s->receiver));
            if (in_len == 0 && out_len2 == 0)
            {
                shutdown(pipeevent_get_fd(s->receiver), SHUT_WR);

                pipeevent_free(s->sender);
                s->sender = NULL;
                pipeevent_free(s->receiver);
                s->receiver = NULL;
                s->sender_eof = 0;
                return;
            }
        }

        if (!progress)
            break;
    }
}

static void on_accept(struct evconnlistener *lev, evutil_socket_t fd,
     struct sockaddr *addr, int socklen, void *ctx)
{
    (void)lev;
    (void)addr;
    (void)socklen;
    struct st *s = (struct st *)ctx;

    // Try to read PROXY protocol header (v1 or v2)
    struct proxy_info pinfo;
    if (read_proxy_header(fd, &pinfo)) {
        print_proxy_info(&pinfo);
    }
    // If no PROXY header detected, data remains in socket buffer (MSG_PEEK)
    // and will be processed as regular data by pipeevent

    if (!s->receiver)
    {
        s->receiver = pipeevent_socket_new(s->base, fd, PEV_OPT_CLOSE_ON_FREE);
        if (!s->receiver)
        {
            perror("pipeevent_socket_new(receiver)");
            evutil_closesocket(fd);
            return;
        }

        pipeevent_setcb(s->receiver, NULL, receiver_writecb, receiver_eventcb, s);
        fprintf(stderr, "receiver connected (fd=%d)\n", fd);
        return;
    }

    if (!s->sender)
    {
        s->sender = pipeevent_socket_new(s->base, fd, PEV_OPT_CLOSE_ON_FREE);
        if (!s->sender)
        {
            perror("pipeevent_socket_new(sender)");
            evutil_closesocket(fd);
            return;
        }

        pipeevent_setcb(s->sender, sender_readcb, NULL, sender_eventcb, s);
        pipeevent_enable(s->sender, EV_READ);

        s->sender_eof = 0;
        fprintf(stderr, "sender connected (fd=%d)\n", fd);
        return;
    }

    fprintf(stderr, "extra client rejected\n");
    evutil_closesocket(fd);
}

int main(int argc, char **argv)
{
    int port = (argc >= 2) ? atoi(argv[1]) : 5555;

    struct st s;
    memset(&s, 0, sizeof(s));
    s.hi = 16u * 1024u * 1024u;
    s.lo = 8u * 1024u * 1024u;

    s.base = event_base_new();
    if (!s.base)
    {
        fprintf(stderr, "event_base_new failed\n");
        return 1;
    }

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(0);
    sin.sin_port = htons((uint16_t)port);

    struct evconnlistener *lev =
        evconnlistener_new_bind(s.base, on_accept, &s,
                                LEV_OPT_REUSEABLE|LEV_OPT_CLOSE_ON_FREE,
                                16, (struct sockaddr *)&sin, sizeof(sin));
    if (!lev)
    {        
        perror("evconnlistener_new_bind");
        event_base_free(s.base);
        return 1;
    }

    fprintf(stderr, "listening on 0.0.0.0:%d\n", port);
    event_base_dispatch(s.base);

    evconnlistener_free(lev);
    reset_session(&s, "shutdown");
    event_base_free(s.base);
    return 0;
}
