/**
 * @file test_protocols.c
 * @brief Unit tests for the DHCP client and DNS resolver against the chip
 *        emulator. Build & run: make test
 */
#include <stdio.h>
#include <string.h>

#include "w5500.h"
#include "w5500_sockets.h"
#include "w5500_registers.h"
#include "w5500_dhcp.h"
#include "w5500_dns.h"
#include "w5500_sntp.h"
#include "w5500_modbus.h"
#include "w5500_mqtt.h"
#include "../src/w5500_dhcp_internal.h"
#include "../src/w5500_dns_internal.h"
#include "../src/w5500_sntp_internal.h"
#include "mock_w5500.h"
static W5500_CONTEXT_STORAGE(w5500_noheap_ctx);

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                       \
    do {                                                                     \
        long _a = (long)(a);                                                 \
        long _b = (long)(b);                                                 \
        if (_a != _b) {                                                      \
            printf("FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__,          \
                   __LINE__, #a, #b, _a, _b);                                \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static w5500_handle_t fixture_open(void)
{
    w5500_plat_if_t plat;
    w5500_handle_t h = NULL;

    mock_w5500_reset();
    mock_w5500_plat(&plat);
    CHECK_EQ(w5500_init(&h, &w5500_noheap_ctx, w5500_context_size(), &plat), W5500_OK);
    CHECK(h != NULL);
    CHECK_EQ(w5500_set_timeout(h, 50u), W5500_OK);
    return h;
}

/* Fill socket 0 TX buffer up to free_bytes and return its Sn_TX_RD. */
static uint16_t tx_leave(uint16_t free_bytes)
{
    uint16_t rd = (uint16_t)(((uint16_t)g_mock.sreg[0][W5500_Sn_TX_RD] << 8) |
                             g_mock.sreg[0][W5500_Sn_TX_RD + 1u]);
    uint16_t sz = g_mock.sreg[0][W5500_Sn_TXBUF_SIZE];
    uint16_t wr;

    if (sz != 1u && sz != 2u && sz != 4u && sz != 8u && sz != 16u) {
        sz = 2u;
    }
    sz = (uint16_t)(sz * 1024u);
    wr = (uint16_t)(rd + sz - free_bytes);
    g_mock.sreg[0][W5500_Sn_TX_WR] = (uint8_t)(wr >> 8);
    g_mock.sreg[0][W5500_Sn_TX_WR + 1u] = (uint8_t)wr;
    return rd;
}

static void tx_restore(uint16_t rd)
{
    g_mock.sreg[0][W5500_Sn_TX_WR] = (uint8_t)(rd >> 8);
    g_mock.sreg[0][W5500_Sn_TX_WR + 1u] = (uint8_t)rd;
}

/* ------------------------------------------------------------------ */
/* DHCP packet builder + event capture                                 */
/* ------------------------------------------------------------------ */

static unsigned g_dhcp_events;
static w5500_dhcp_event_t g_dhcp_last;

static void dhcp_cb(w5500_dhcp_t *dhcp, w5500_dhcp_event_t event, void *arg)
{
    (void)dhcp;
    (void)arg;
    g_dhcp_events++;
    g_dhcp_last = event;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t build_reply(uint8_t *b, uint8_t type, const uint8_t xid[4],
                            const uint8_t yiaddr[4], const uint8_t mask[4],
                            const uint8_t gw[4], const uint8_t dns[4],
                            uint32_t lease_s, const uint8_t server[4])
{
    uint16_t off = 240u;

    memset(b, 0, 512);
    b[0] = 2u; /* BOOTREPLY */
    b[1] = 1u;
    b[2] = 6u;
    memcpy(b + 4, xid, 4u);
    if (yiaddr != NULL) {
        memcpy(b + 16, yiaddr, 4u);
    }
    b[236] = 0x63u;
    b[237] = 0x82u;
    b[238] = 0x53u;
    b[239] = 0x63u;

    b[off++] = 53u;
    b[off++] = 1u;
    b[off++] = type;
    if (server != NULL) {
        b[off++] = 54u;
        b[off++] = 4u;
        memcpy(b + off, server, 4u);
        off = (uint16_t)(off + 4u);
    }
    if (lease_s != 0u) {
        b[off++] = 51u;
        b[off++] = 4u;
        put32(b + off, lease_s);
        off = (uint16_t)(off + 4u);
    }
    if (mask != NULL) {
        b[off++] = 1u;
        b[off++] = 4u;
        memcpy(b + off, mask, 4u);
        off = (uint16_t)(off + 4u);
    }
    if (gw != NULL) {
        b[off++] = 3u;
        b[off++] = 4u;
        memcpy(b + off, gw, 4u);
        off = (uint16_t)(off + 4u);
    }
    if (dns != NULL) {
        b[off++] = 6u;
        b[off++] = 4u;
        memcpy(b + off, dns, 4u);
        off = (uint16_t)(off + 4u);
    }
    b[off++] = 255u;
    return off;
}

static void test_dhcp_parse(void)
{
    uint8_t pkt[512];
    uint8_t xid[4] = {1, 2, 3, 4};
    uint8_t ip[4] = {192, 168, 1, 50};
    uint8_t mask[4] = {255, 255, 255, 0};
    uint8_t gw[4] = {192, 168, 1, 1};
    uint8_t dns[4] = {8, 8, 8, 8};
    uint8_t srv[4] = {192, 168, 1, 1};
    w5500_dhcp_parse_t m;
    uint16_t len;

    len = build_reply(pkt, 5u, xid, ip, mask, gw, dns, 60u, srv);
    CHECK_EQ(w5500_dhcp_parse_packet(pkt, len, &m), 0);
    CHECK_EQ(m.msg_type, 5);
    CHECK_EQ(m.has_ip, 1);
    CHECK_EQ(m.ip[3], 50);
    CHECK_EQ(m.has_lease, 1);
    CHECK_EQ(m.lease_s, 60u);
    CHECK_EQ(m.has_mask, 1);
    CHECK_EQ(m.mask[2], 255);
    CHECK_EQ(m.has_gw, 1);
    CHECK_EQ(m.gw[3], 1);
    CHECK_EQ(m.has_dns, 1);
    CHECK_EQ(m.dns[0], 8);
    CHECK_EQ(m.has_server, 1);
    CHECK_EQ(m.server[2], 1);

    /* Truncated option payload, bad cookie, wrong op: all rejected. */
    CHECK_EQ(w5500_dhcp_parse_packet(pkt, 100u, &m), -1);
    CHECK_EQ(w5500_dhcp_parse_packet(pkt, (uint16_t)(len - 2u), &m), -1);
    pkt[236] = 0u;
    CHECK_EQ(w5500_dhcp_parse_packet(pkt, len, &m), -1);
    pkt[236] = 0x63u;
    pkt[0] = 1u;
    CHECK_EQ(w5500_dhcp_parse_packet(pkt, len, &m), -1);
    CHECK_EQ(w5500_dhcp_parse_packet(NULL, len, &m), -1);
}

static void test_dhcp_flow(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    static const uint8_t bcast_lease_ip[4] = {10, 0, 0, 77};
    static const uint8_t mask[4] = {255, 255, 255, 0};
    static const uint8_t gw[4] = {10, 0, 0, 1};
    static const uint8_t dns[4] = {10, 0, 0, 2};
    static const uint8_t srv[4] = {10, 0, 0, 1};
    uint8_t reply[512];
    uint8_t xid[4];
    uint8_t got[4];
    uint16_t len;
    uint32_t now = 0u;

    CHECK(w5500_dhcp_size() <= sizeof(mem));
    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK(d != NULL);
    CHECK_EQ(w5500_dhcp_start(d, now), W5500_OK);

    /* DISCOVER left the socket and is captured by the emulator. */
    CHECK(g_mock.last_sent_len[0] >= 240u);
    CHECK_EQ(g_mock.last_sent[0][0], 1);
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_SR], W5500_SOCK_UDP);
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);

    /* Clear the SEND_DONE so the client may transmit again. */
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* OFFER -> client must answer with REQUEST (option 53 == 3). */
    len = build_reply(reply, 2u, xid, bcast_lease_ip, mask, gw, dns, 120u, srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][240], 53);
    CHECK_EQ(g_mock.last_sent[0][242], 3);
    CHECK_EQ(g_dhcp_events, 0u);

    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* ACK -> BOUND, chip reconfigured, lease readable. */
    len = build_reply(reply, 5u, xid, bcast_lease_ip, mask, gw, dns, 120u, srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);
    CHECK_EQ(g_dhcp_last, W5500_DHCP_EVENT_BOUND);

    CHECK_EQ(w5500_get_ip(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, bcast_lease_ip, 4), 0);
    CHECK_EQ(w5500_get_subnet_mask(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, mask, 4), 0);
    CHECK_EQ(w5500_get_gateway(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, gw, 4), 0);
    CHECK_EQ(w5500_dhcp_get_config(d, NULL, NULL, NULL, got), W5500_OK);
    CHECK_EQ(memcmp(got, dns, 4), 0);

    /* At 50% of the lease the client re-requests; ACK -> RENEWED. */
    now = 60000u;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][240], 53);
    CHECK_EQ(g_mock.last_sent[0][242], 3);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_reply(reply, 5u, xid, bcast_lease_ip, mask, gw, dns, 120u, srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 2u);
    CHECK_EQ(g_dhcp_last, W5500_DHCP_EVENT_RENEWED);

    w5500_dhcp_stop(d);
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_SR], W5500_SOCK_CLOSED);
    w5500_deinit(h);

    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);
}

static void test_dhcp_busy_send(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 4, 4, 4, 4, 4};
    uint32_t t;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    g_mock.send_stall = 1u;
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], 0u);

    /* A pending SEND must not burn retry attempts while the lease is pending. */
    for (t = 4000u; t <= 16000u; t += 4000u) {
        CHECK_EQ(w5500_poll(h), W5500_OK);
        CHECK_EQ(w5500_dhcp_poll(d, t), W5500_OK);
        CHECK_EQ(g_dhcp_events, 0u);
    }
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_SR], W5500_SOCK_UDP);

    g_mock.send_stall = 0u;
    mock_w5500_complete_send(0);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 16000u), W5500_OK);
    CHECK(g_mock.last_sent_len[0] >= 240u);
    CHECK_EQ(g_mock.last_sent[0][242], 1u);
    CHECK_EQ(g_dhcp_events, 0u);

    w5500_dhcp_stop(d);
    w5500_deinit(h);
}

static void test_dhcp_tx_full_waits(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 5, 5, 5, 5, 5};
    uint16_t rd;
    uint16_t wr;
    uint16_t sz;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* Leave only 16 bytes of TX space: the retry must not send a truncated
       DHCP packet. */
    rd = (uint16_t)(((uint16_t)g_mock.sreg[0][W5500_Sn_TX_RD] << 8) |
                    g_mock.sreg[0][W5500_Sn_TX_RD + 1u]);
    sz = g_mock.sreg[0][W5500_Sn_TXBUF_SIZE];
    if (sz != 1u && sz != 2u && sz != 4u && sz != 8u && sz != 16u) {
        sz = 2u; /* mock default when the register is unset */
    }
    sz = (uint16_t)(sz * 1024u);
    wr = (uint16_t)(rd + sz - 16u);
    g_mock.sreg[0][W5500_Sn_TX_WR] = (uint8_t)(wr >> 8);
    g_mock.sreg[0][W5500_Sn_TX_WR + 1u] = (uint8_t)wr;
    g_mock.last_sent_len[0] = 0u;
    CHECK_EQ(w5500_dhcp_poll(d, 4000u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], 0u);

    /* Space is back: the same retry timer sends the full DISCOVER. */
    g_mock.sreg[0][W5500_Sn_TX_WR] = (uint8_t)(rd >> 8);
    g_mock.sreg[0][W5500_Sn_TX_WR + 1u] = (uint8_t)rd;
    CHECK_EQ(w5500_dhcp_poll(d, 4000u), W5500_OK);
    CHECK(g_mock.last_sent_len[0] >= 240u);
    CHECK_EQ(g_mock.last_sent[0][242], 1u);
    CHECK_EQ(g_dhcp_events, 0u);

    w5500_dhcp_stop(d);
    w5500_deinit(h);
}

static void test_dhcp_renew_unicast_and_nak(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 8, 9, 10, 11, 12};
    static const uint8_t ip[4] = {10, 0, 0, 77};
    static const uint8_t mask[4] = {255, 255, 255, 0};
    static const uint8_t gw[4] = {10, 0, 0, 1};
    static const uint8_t dns_srv[4] = {10, 0, 0, 2};
    static const uint8_t zero[4] = {0, 0, 0, 0};
    uint8_t reply[512];
    uint8_t xid[4];
    uint8_t got[4];
    uint16_t len;
    uint32_t now = 1000u;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* DISCOVER -> OFFER -> REQUEST -> ACK. */
    len = build_reply(reply, 2u, xid, ip, mask, gw, dns_srv, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_reply(reply, 5u, xid, ip, mask, gw, dns_srv, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);

    /* At half the lease, RENEW goes unicast to the server (option 54). */
    now = 61000u;
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_DIPR], gw[0]);
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_DIPR + 3u], gw[3]);
    CHECK_EQ(g_mock.last_sent[0][242], 3u); /* REQUEST */

    /* NAK in RENEWING -> DISCOVER with a new transaction id. */
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);
    len = build_reply(reply, 6u, xid, NULL, NULL, NULL, NULL, 0u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK); /* clear SEND_DONE from RENEW */
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][242], 1u); /* DISCOVER */
    CHECK_EQ(g_dhcp_events, 1u);             /* no extra event */
    CHECK_EQ(w5500_get_ip(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);
    CHECK_EQ(w5500_dhcp_get_config(d, got, NULL, NULL, NULL), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);

    w5500_dhcp_stop(d);
    w5500_deinit(h);
}

static void test_dhcp_expiry_clears_lease(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 6, 6, 6, 6, 6};
    static const uint8_t ip[4] = {10, 0, 0, 77};
    static const uint8_t mask[4] = {255, 255, 255, 0};
    static const uint8_t gw[4] = {10, 0, 0, 1};
    static const uint8_t dns[4] = {10, 0, 0, 2};
    static const uint8_t zero[4] = {0, 0, 0, 0};
    uint8_t reply[512];
    uint8_t xid[4];
    uint8_t got[4];
    uint16_t len;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    len = build_reply(reply, 2u, xid, ip, mask, gw, dns, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 0u), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_reply(reply, 5u, xid, ip, mask, gw, dns, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);
    CHECK_EQ(w5500_get_ip(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, ip, 4u), 0);

    /* Clock jump past both T1 and T2 goes straight to DISCOVER and clears
       the expired lease from the chip and get_config(). */
    CHECK_EQ(w5500_dhcp_poll(d, 200000u), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);
    CHECK_EQ(g_mock.last_sent[0][242], 1u); /* DISCOVER, not RENEW */
    CHECK_EQ(w5500_get_ip(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);
    CHECK_EQ(w5500_get_gateway(h, got), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);
    CHECK_EQ(w5500_dhcp_get_config(d, got, NULL, NULL, NULL), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);
    CHECK_EQ(w5500_dhcp_get_config(d, NULL, NULL, NULL, got), W5500_OK);
    CHECK_EQ(memcmp(got, zero, 4u), 0);

    w5500_dhcp_stop(d);
    w5500_deinit(h);
    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);
}

static void test_dhcp_reply_validation(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 7, 7, 7, 7, 7};
    static const uint8_t ip[4] = {10, 0, 0, 77};
    static const uint8_t mask[4] = {255, 255, 255, 0};
    static const uint8_t gw[4] = {10, 0, 0, 1};
    static const uint8_t dns[4] = {10, 0, 0, 2};
    static const uint8_t bad_srv[4] = {10, 0, 0, 9};
    static const uint8_t zero_srv[4] = {0, 0, 0, 0};
    uint8_t reply[512];
    uint8_t xid[4];
    uint16_t len;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* OFFER with an all-zero server id is ignored. */
    len = build_reply(reply, 2u, xid, ip, mask, gw, dns, 120u, zero_srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][242], 1u); /* still DISCOVER */

    len = build_reply(reply, 2u, xid, ip, mask, gw, dns, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][242], 3u); /* REQUEST */
    CHECK_EQ(w5500_poll(h), W5500_OK);

    len = build_reply(reply, 5u, xid, ip, mask, gw, dns, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);

    /* Renew ACK from another server id is ignored. */
    CHECK_EQ(w5500_dhcp_poll(d, 60000u), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][242], 3u);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_reply(reply, 5u, xid, ip, mask, gw, dns, 120u, bad_srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 60000u), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);

    len = build_reply(reply, 5u, xid, ip, mask, gw, dns, 120u, gw);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, 60000u), W5500_OK);
    CHECK_EQ(g_dhcp_events, 2u);
    CHECK_EQ(g_dhcp_last, W5500_DHCP_EVENT_RENEWED);

    w5500_dhcp_stop(d);
    w5500_deinit(h);
}

static void test_dhcp_nak_and_timeout(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    uint8_t mac[6] = {0x02, 1, 2, 3, 4, 5};
    static const uint8_t ip[4] = {10, 0, 0, 90};
    static const uint8_t srv[4] = {10, 0, 0, 1};
    uint8_t reply[512];
    uint8_t xid[4];
    uint16_t len;
    uint32_t now = 0u;

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, mem, sizeof(mem), h, mac, dhcp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, now), W5500_OK);
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* OFFER, then a NAK while REQUESTING -> back to DISCOVER. */
    len = build_reply(reply, 2u, xid, ip, NULL, NULL, NULL, 0u, srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    len = build_reply(reply, 6u, xid, NULL, NULL, NULL, NULL, 0u, srv);
    mock_w5500_inject_rx(0, reply, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_mock.last_sent[0][242], 1); /* DISCOVER again */
    memcpy(xid, g_mock.last_sent[0] + 4, 4u);

    /* No answers: 4 attempts, 4 s apart, then FAILED and socket closed. */
    now = 4000u;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 0u);
    now = 8000u;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    now = 12000u;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 0u);
    now = 16000u;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dhcp_poll(d, now), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);
    CHECK_EQ(g_dhcp_last, W5500_DHCP_EVENT_FAILED);
    CHECK_EQ(g_mock.sreg[0][W5500_Sn_SR], W5500_SOCK_CLOSED);
    w5500_deinit(h);
}

/* ------------------------------------------------------------------ */
/* DNS                                                                 */
/* ------------------------------------------------------------------ */

static unsigned g_dns_results;
static w5500_result_t g_dns_status;
static uint8_t g_dns_ip[4];

static void dns_cb(w5500_dns_t *dns, const uint8_t ip[4],
                   w5500_result_t status, void *arg)
{
    (void)dns;
    (void)arg;
    g_dns_results++;
    g_dns_status = status;
    memcpy(g_dns_ip, ip, 4u);
}

static uint16_t build_dns_answer(uint8_t *b, uint16_t qid, uint8_t rcode,
                                 uint8_t ancount, const uint8_t ip[4])
{
    /* Header + question for "example.com" + one A answer. */
    static const uint8_t qname[] = {7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
                                    3, 'c', 'o', 'm', 0};
    uint16_t off = 12u;

    memset(b, 0, 512);
    b[0] = (uint8_t)(qid >> 8);
    b[1] = (uint8_t)qid;
    b[2] = 0x81u;
    b[3] = (uint8_t)(0x80u | rcode);
    b[5] = 1u; /* QDCOUNT */
    b[7] = ancount;

    memcpy(b + off, qname, sizeof(qname));
    off = (uint16_t)(off + sizeof(qname));
    b[off++] = 0u;
    b[off++] = 1u; /* A */
    b[off++] = 0u;
    b[off++] = 1u; /* IN */

    if (ancount != 0u) {
        b[off++] = 0xC0u; /* compression pointer to the question name */
        b[off++] = 0x0Cu;
        b[off++] = 0u;
        b[off++] = 1u; /* A */
        b[off++] = 0u;
        b[off++] = 1u; /* IN */
        put32(b + off, 60u);
        off = (uint16_t)(off + 4u);
        b[off++] = 0u;
        b[off++] = 4u; /* RDLENGTH */
        memcpy(b + off, ip, 4u);
        off = (uint16_t)(off + 4u);
    }
    return off;
}

static void test_dns_parse(void)
{
    uint8_t pkt[512];
    uint8_t ip[4];
    uint16_t len;

    ip[0] = 93;
    ip[1] = 184;
    ip[2] = 216;
    ip[3] = 34;
    len = build_dns_answer(pkt, 0x1234u, 0u, 1u, ip);
    memset(ip, 0, sizeof(ip));
    CHECK_EQ(w5500_dns_parse_response(pkt, len, 0x1234u, ip), 0);
    CHECK_EQ(ip[2], 216);

    /* Wrong id, NXDOMAIN, no answers, truncations: rejected. */
    CHECK_EQ(w5500_dns_parse_response(pkt, len, 0x4321u, ip), -1);
    len = build_dns_answer(pkt, 0x1234u, 3u, 1u, ip);
    CHECK_EQ(w5500_dns_parse_response(pkt, len, 0x1234u, ip), -1);
    len = build_dns_answer(pkt, 0x1234u, 0u, 0u, ip);
    CHECK_EQ(w5500_dns_parse_response(pkt, len, 0x1234u, ip), -1);
    len = build_dns_answer(pkt, 0x1234u, 0u, 1u, ip);
    CHECK_EQ(w5500_dns_parse_response(pkt, 11u, 0x1234u, ip), -1);
    CHECK_EQ(w5500_dns_parse_response(pkt, (uint16_t)(len - 2u), 0x1234u, ip),
             -1);
    CHECK_EQ(w5500_dns_parse_response(NULL, len, 0x1234u, ip), -1);
}

static void test_dns_query_and_answer(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dns_t *d = NULL;
    static const uint8_t server[4] = {8, 8, 8, 8};
    static const uint8_t answer[4] = {93, 184, 216, 34};
    uint8_t pkt[512];
    uint16_t qid;
    uint16_t len;

    CHECK(w5500_dns_size() <= sizeof(mem));
    g_dns_results = 0u;
    CHECK_EQ(w5500_dns_init(&d, mem, sizeof(mem), h, server, dns_cb, NULL),
             W5500_OK);

    /* Bad names are rejected before any I/O. */
    CHECK_EQ(w5500_dns_start(d, "", 0u), W5500_ERR_PARAM);
    CHECK_EQ(w5500_dns_start(d, "a..b", 0u), W5500_ERR_PARAM);
    CHECK_EQ(w5500_dns_start(d, NULL, 0u), W5500_ERR_PARAM);

    CHECK_EQ(w5500_dns_start(d, "example.com", 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], 12u + 13u + 4u); /* header+qname+qtype */
    qid = (uint16_t)(((uint16_t)g_mock.last_sent[0][0] << 8) |
                     g_mock.last_sent[0][1]);
    CHECK_EQ(g_mock.last_sent[0][12], 7); /* first label length */

    CHECK_EQ(w5500_poll(h), W5500_OK); /* clear SEND_DONE */

    len = build_dns_answer(pkt, qid, 0u, 1u, answer);
    mock_w5500_inject_rx(0, pkt, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_dns_results, 1u);
    CHECK_EQ(g_dns_status, W5500_OK);
    CHECK_EQ(memcmp(g_dns_ip, answer, 4), 0);

    /* NXDOMAIN completes immediately with ERR_STATE. */
    CHECK_EQ(w5500_dns_start(d, "example.com", 0u), W5500_OK);
    qid = (uint16_t)(((uint16_t)g_mock.last_sent[0][0] << 8) |
                     g_mock.last_sent[0][1]);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_dns_answer(pkt, qid, 3u, 0u, answer);
    mock_w5500_inject_rx(0, pkt, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_dns_results, 2u);
    CHECK_EQ(g_dns_status, W5500_ERR_STATE);

    w5500_dns_stop(d);
    w5500_deinit(h);
    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);
}

static void test_dns_timeout(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dns_t *d = NULL;
    static const uint8_t server[4] = {1, 1, 1, 1};

    g_dns_results = 0u;
    CHECK_EQ(w5500_dns_init(&d, mem, sizeof(mem), h, server, dns_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dns_start(d, "example.com", 0u), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 1999u), W5500_OK);
    CHECK_EQ(g_dns_results, 0u);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 2000u), W5500_OK); /* attempt 2 */
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 4000u), W5500_OK); /* attempt 3 */
    CHECK_EQ(g_dns_results, 0u);
    CHECK_EQ(w5500_dns_poll(d, 6000u), W5500_OK); /* retries exhausted */
    CHECK_EQ(g_dns_results, 1u);
    CHECK_EQ(g_dns_status, W5500_ERR_TIMEOUT);
    w5500_dns_stop(d);
    w5500_deinit(h);
}

static void test_dns_tx_full_defers(void)
{
    static uint8_t mem[4096];
    w5500_handle_t h = fixture_open();
    w5500_dns_t *d = NULL;
    static const uint8_t server[4] = {1, 1, 1, 1};
    static const uint8_t answer[4] = {93, 184, 216, 34};
    uint8_t pkt[512];
    uint16_t qid;
    uint16_t len;
    uint16_t rd;

    g_dns_results = 0u;
    CHECK_EQ(w5500_dns_init(&d, mem, sizeof(mem), h, server, dns_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_dns_start(d, "example.com", 0u), W5500_OK);
    qid = (uint16_t)(((uint16_t)g_mock.last_sent[0][0] << 8) |
                     g_mock.last_sent[0][1]);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    len = build_dns_answer(pkt, qid, 0u, 1u, answer);
    mock_w5500_inject_rx(0, pkt, len);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_dns_poll(d, 0u), W5500_OK);
    CHECK_EQ(g_dns_results, 1u);

    /* Second query: leave too little TX space for the datagram. */
    g_mock.last_sent_len[0] = 0u;
    rd = tx_leave(16u);
    CHECK_EQ(w5500_dns_start(d, "example.com", 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], 0u); /* not sent yet */
    /* The next poll retries immediately (attempt not burned) once space is back. */
    tx_restore(rd);
    CHECK_EQ(w5500_dns_poll(d, 0u), W5500_OK);
    CHECK(g_mock.last_sent_len[0] >= 12u);
    w5500_dns_stop(d);
    w5500_deinit(h);
}

/* ------------------------------------------------------------------ */
/* SNTP                                                                */
/* ------------------------------------------------------------------ */

static unsigned g_sntp_results;
static uint32_t g_sntp_time;
static w5500_result_t g_sntp_status;

static void sntp_cb(w5500_sntp_t *sntp, uint32_t unix_time,
                    w5500_result_t status, void *arg)
{
    (void)sntp;
    (void)arg;
    g_sntp_results++;
    g_sntp_status = status;
    g_sntp_time = unix_time;
}

static void build_sntp_reply(uint8_t *b, uint32_t unix_time)
{
    uint32_t ntp = unix_time + W5500_SNTP_UNIX_DELTA;

    memset(b, 0, W5500_SNTP_PKT_LEN);
    b[0] = 0x24u; /* LI 0, VN 4, mode 4 (server) */
    b[1] = 2u;    /* stratum */
    b[40] = (uint8_t)(ntp >> 24);
    b[41] = (uint8_t)(ntp >> 16);
    b[42] = (uint8_t)(ntp >> 8);
    b[43] = (uint8_t)ntp;
}

static void test_sntp_parse(void)
{
    uint8_t pkt[W5500_SNTP_PKT_LEN];
    uint32_t t = 0u;

    build_sntp_reply(pkt, 1700000000u);
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), 0);
    CHECK_EQ(t, 1700000000u);

    pkt[0] = 0x23u; /* mode 3: client reply, not a server answer */
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), -1);
    build_sntp_reply(pkt, 1700000000u);
    pkt[0] = 0xE4u; /* LI=3: clock unsynchronised */
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), -1);
    build_sntp_reply(pkt, 1700000000u);
    pkt[1] = 0u; /* kiss-of-death */
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), -1);
    build_sntp_reply(pkt, 1700000000u);
    memset(pkt + 40, 0, 4);
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), -1);
    build_sntp_reply(pkt, 0u); /* Unix epoch is not a usable reply time */
    CHECK_EQ(w5500_sntp_parse_response(pkt, sizeof(pkt), &t), -1);
    build_sntp_reply(pkt, 1700000000u);
    CHECK_EQ(w5500_sntp_parse_response(pkt, 47u, &t), -1);
    CHECK_EQ(w5500_sntp_parse_response(NULL, sizeof(pkt), &t), -1);
}

static void test_sntp_flow(void)
{
    static uint8_t mem[1024];
    w5500_handle_t h = fixture_open();
    w5500_sntp_t *s = NULL;
    static const uint8_t server[4] = {192, 168, 1, 1};
    uint8_t pkt[W5500_SNTP_PKT_LEN];

    CHECK(w5500_sntp_size() <= sizeof(mem));
    g_sntp_results = 0u;
    CHECK_EQ(w5500_sntp_init(&s, mem, sizeof(mem), h, server, sntp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_sntp_start(s, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], W5500_SNTP_PKT_LEN);
    CHECK_EQ(g_mock.last_sent[0][0] & 0x07u, 3u); /* client mode */

    CHECK_EQ(w5500_poll(h), W5500_OK); /* clear SEND_DONE */

    build_sntp_reply(pkt, 1700000000u);
    mock_w5500_inject_rx(0, pkt, sizeof(pkt));
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_sntp_poll(s, 0u), W5500_OK);
    CHECK_EQ(g_sntp_results, 1u);
    CHECK_EQ(g_sntp_status, W5500_OK);
    CHECK_EQ(g_sntp_time, 1700000000u);

    /* No answer: 3 attempts 2 s apart, then TIMEOUT. */
    CHECK_EQ(w5500_sntp_start(s, 0u), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_sntp_poll(s, 2000u), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_sntp_poll(s, 4000u), W5500_OK);
    CHECK_EQ(w5500_sntp_poll(s, 6000u), W5500_OK);
    CHECK_EQ(g_sntp_results, 2u);
    CHECK_EQ(g_sntp_status, W5500_ERR_TIMEOUT);

    w5500_sntp_stop(s);
    w5500_deinit(h);
    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);
}

static void test_sntp_tx_full_defers(void)
{
    static uint8_t mem[1024];
    w5500_handle_t h = fixture_open();
    w5500_sntp_t *s = NULL;
    static const uint8_t server[4] = {192, 168, 1, 1};
    uint8_t pkt[W5500_SNTP_PKT_LEN];
    uint16_t rd;

    g_sntp_results = 0u;
    CHECK_EQ(w5500_sntp_init(&s, mem, sizeof(mem), h, server, sntp_cb, NULL),
             W5500_OK);
    CHECK_EQ(w5500_sntp_start(s, 0u), W5500_OK);
    CHECK_EQ(w5500_poll(h), W5500_OK);
    build_sntp_reply(pkt, 1700000000u);
    mock_w5500_inject_rx(0, pkt, sizeof(pkt));
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(w5500_sntp_poll(s, 0u), W5500_OK);
    CHECK_EQ(g_sntp_results, 1u);

    g_mock.last_sent_len[0] = 0u;
    rd = tx_leave(16u);
    CHECK_EQ(w5500_sntp_start(s, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], 0u);
    tx_restore(rd);
    CHECK_EQ(w5500_sntp_poll(s, 0u), W5500_OK);
    CHECK_EQ(g_mock.last_sent_len[0], W5500_SNTP_PKT_LEN);
    w5500_sntp_stop(s);
    w5500_deinit(h);
}

/* A driver-released socket (chip TIMEOUT) must clear the module's socket
   pointer and finish the request once, rather than leaving a stale handle. */
static void test_protocol_socket_loss(void)
{
    static uint8_t dhcp_mem[4096];
    static uint8_t dns_mem[4096];
    static uint8_t sntp_mem[1024];
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    w5500_dns_t *dns = NULL;
    w5500_sntp_t *s = NULL;
    uint8_t mac[6] = {0x02, 1, 2, 3, 4, 5};
    static const uint8_t server[4] = {10, 0, 0, 1};

    g_dhcp_events = 0u;
    CHECK_EQ(w5500_dhcp_init(&d, dhcp_mem, sizeof(dhcp_mem), h, mac,
                             dhcp_cb, NULL), W5500_OK);
    CHECK_EQ(w5500_dhcp_start(d, 0u), W5500_OK);
    g_mock.sreg[0][W5500_Sn_IR] |= W5500_Sn_IR_TIMEOUT;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(g_dhcp_events, 1u);
    CHECK_EQ(g_dhcp_last, W5500_DHCP_EVENT_FAILED);
    CHECK_EQ(w5500_dhcp_poll(d, 1u), W5500_ERR_STATE);

    g_dns_results = 0u;
    CHECK_EQ(w5500_dns_init(&dns, dns_mem, sizeof(dns_mem), h, server,
                            dns_cb, NULL), W5500_OK);
    CHECK_EQ(w5500_dns_start(dns, "example.com", 0u), W5500_OK);
    g_mock.sreg[0][W5500_Sn_IR] |= W5500_Sn_IR_TIMEOUT;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(g_dns_results, 1u);
    CHECK_EQ(g_dns_status, W5500_ERR_TIMEOUT);
    CHECK_EQ(w5500_dns_poll(dns, 1u), W5500_ERR_STATE);

    g_sntp_results = 0u;
    CHECK_EQ(w5500_sntp_init(&s, sntp_mem, sizeof(sntp_mem), h, server,
                             sntp_cb, NULL), W5500_OK);
    CHECK_EQ(w5500_sntp_start(s, 0u), W5500_OK);
    g_mock.sreg[0][W5500_Sn_IR] |= W5500_Sn_IR_TIMEOUT;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(g_sntp_results, 1u);
    CHECK_EQ(g_sntp_status, W5500_ERR_TIMEOUT);
    CHECK_EQ(w5500_sntp_poll(s, 1u), W5500_ERR_STATE);

    w5500_deinit(h);
    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);
}

/* ------------------------------------------------------------------ */

/* Every *_init() rejects short storage (NOMEM) and misaligned storage (PARAM). */
static w5500_result_t mb_read_stub(uint8_t unit, uint8_t fc, uint16_t addr,
                                   uint16_t count, uint16_t *regs, void *arg)
{
    (void)unit; (void)fc; (void)addr; (void)count; (void)regs; (void)arg;
    return W5500_OK;
}

static w5500_result_t mb_write_stub(uint8_t unit, uint16_t addr,
                                    uint16_t count, const uint16_t *regs,
                                    void *arg)
{
    (void)unit; (void)addr; (void)count; (void)regs; (void)arg;
    return W5500_OK;
}

static void mb_client_stub(w5500_modbus_client_t *cli, w5500_result_t status,
                           const uint16_t *regs, uint16_t count, void *arg)
{
    (void)cli; (void)status; (void)regs; (void)count; (void)arg;
}

static void mqtt_stub(w5500_mqtt_t *cli, w5500_mqtt_event_t ev,
                      const uint8_t *topic, uint16_t topic_len,
                      const uint8_t *payload, uint16_t payload_len, void *arg)
{
    (void)cli; (void)ev; (void)topic; (void)topic_len;
    (void)payload; (void)payload_len; (void)arg;
}

static void test_storage_alignment(void)
{
    static W5500_STORAGE(st, 4096);
    uint8_t *odd = st.raw + 1; /* one byte off the W5500_CONTEXT_ALIGN grid */
    uint8_t mac[6] = {2, 0, 0, 0, 0, 1};
    uint8_t ip[4] = {10, 0, 0, 1};
    w5500_handle_t h = fixture_open();
    w5500_dhcp_t *d = NULL;
    w5500_dns_t *dns = NULL;
    w5500_sntp_t *s = NULL;
    w5500_modbus_server_t *srv = NULL;
    w5500_modbus_client_t *cli = NULL;
    w5500_mqtt_t *mq = NULL;

    CHECK_EQ(w5500_dhcp_init(&d, odd, sizeof(st) - 1, h, mac, dhcp_cb, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_dhcp_init(&d, st.raw, 16, h, mac, dhcp_cb, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_dhcp_init(&d, st.raw, sizeof(st), h, mac, dhcp_cb, NULL), W5500_OK);

    CHECK_EQ(w5500_dns_init(&dns, odd, sizeof(st) - 1, h, ip, dns_cb, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_dns_init(&dns, st.raw, 16, h, ip, dns_cb, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_dns_init(&dns, st.raw, sizeof(st), h, ip, dns_cb, NULL), W5500_OK);

    CHECK_EQ(w5500_sntp_init(&s, odd, sizeof(st) - 1, h, ip, sntp_cb, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_sntp_init(&s, st.raw, 16, h, ip, sntp_cb, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_sntp_init(&s, st.raw, sizeof(st), h, ip, sntp_cb, NULL), W5500_OK);

    CHECK_EQ(w5500_modbus_server_init(&srv, odd, sizeof(st) - 1, h, 502, 1,
                                      mb_read_stub, mb_write_stub, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_modbus_server_init(&srv, st.raw, 16, h, 502, 1,
                                      mb_read_stub, mb_write_stub, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_modbus_server_init(&srv, st.raw, sizeof(st), h, 502, 1,
                                      mb_read_stub, mb_write_stub, NULL), W5500_OK);

    CHECK_EQ(w5500_modbus_client_init(&cli, odd, sizeof(st) - 1, h, ip, 502,
                                      mb_client_stub, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_modbus_client_init(&cli, st.raw, 16, h, ip, 502,
                                      mb_client_stub, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_modbus_client_init(&cli, st.raw, sizeof(st), h, ip, 502,
                                      mb_client_stub, NULL), W5500_OK);

    CHECK_EQ(w5500_mqtt_init(&mq, odd, sizeof(st) - 1, h, ip, 1883, "dev",
                             mqtt_stub, NULL), W5500_ERR_PARAM);
    CHECK_EQ(w5500_mqtt_init(&mq, st.raw, 16, h, ip, 1883, "dev",
                             mqtt_stub, NULL), W5500_ERR_NOMEM);
    CHECK_EQ(w5500_mqtt_init(&mq, st.raw, sizeof(st), h, ip, 1883, "dev",
                             mqtt_stub, NULL), W5500_OK);

    w5500_deinit(h);
}

int main(void)
{
    test_dhcp_parse();
    test_dhcp_flow();
    test_dhcp_nak_and_timeout();
    test_dhcp_renew_unicast_and_nak();
    test_dhcp_busy_send();
    test_dhcp_tx_full_waits();
    test_dhcp_expiry_clears_lease();
    test_dhcp_reply_validation();
    test_dns_parse();
    test_dns_query_and_answer();
    test_dns_timeout();
    test_dns_tx_full_defers();
    test_sntp_parse();
    test_sntp_flow();
    test_sntp_tx_full_defers();
    test_protocol_socket_loss();
    test_storage_alignment();

    if (g_failures == 0) {
        printf("OK: all protocol tests passed\n");
        return 0;
    }
    printf("%d check(s) FAILED\n", g_failures);
    return 1;
}
