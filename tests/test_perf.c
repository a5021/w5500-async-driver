/**
 * @file test_perf.c
 * @brief Analytic performance baseline: SPI transaction counts per operation.
 *
 * No hardware. Uses the chip emulator and w5500_stats_t to record how many
 * SPI frames (w5500_ll_read/write) each public operation issues, locking in
 * a baseline so later size/speed work cannot silently add traffic.
 */
#include <stdio.h>
#include <string.h>

#include "w5500.h"
#include "w5500_sockets.h"
#include "mock_w5500.h"
static W5500_CONTEXT_STORAGE(w5500_noheap_ctx);

static int g_failures;

/* One 16-bit counter read is 1 SPI transaction with the single-read knob. */
#ifdef W5500_READ16_STABLE_SINGLE
#define READ16_TXN 1u
#else
#define READ16_TXN 2u
#endif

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

static void noop_cb(w5500_socket_t sock, w5500_event_t ev,
                    w5500_result_t status, void *arg)
{
    (void)sock;
    (void)ev;
    (void)status;
    (void)arg;
}

int main(void)
{
    w5500_plat_if_t plat;
    w5500_handle_t h = NULL;
    w5500_socket_t s = NULL;
#ifdef W5500_NO_STATS
    printf("OK: perf baseline skipped (W5500_NO_STATS)\n");
    return 0;
#endif
    w5500_stats_t st;
    w5500_result_t rc;
    uint16_t n = 0u;
    uint32_t before;

    mock_w5500_reset();
    mock_w5500_plat(&plat);
    CHECK_EQ(w5500_init(&h, &w5500_noheap_ctx, w5500_context_size(), &plat), W5500_OK);
    CHECK_EQ(w5500_set_timeout(h, 4u), W5500_OK);
    w5500_stats_reset(&st);
    CHECK_EQ(w5500_set_stats(h, &st), W5500_OK);

    /* w5500_check(): VERSIONR + RTR + PHYCFGR = 3 reads. */
    before = st.spi_transfers;
    CHECK_EQ(w5500_check(h), W5500_OK);
    CHECK_EQ(st.spi_transfers - before, 3u);

    /* Open a TCP socket. */
    CHECK_EQ(w5500_socket_open(h, W5500_PROTO_TCP, 5000u, noop_cb, NULL, &s),
             W5500_OK);
    CHECK(s != NULL);
    CHECK_EQ(w5500_poll(h), W5500_OK);

    /* w5500_socket_tx_free(): one 16-bit Sn_TX_FSR read; default
       w5500_read16_consistent double-samples => 2 SPI transactions. */
    before = st.spi_transfers;
    CHECK_EQ(w5500_socket_tx_free(s, &n), W5500_OK);
    CHECK_EQ(st.spi_transfers - before, READ16_TXN);

    /* w5500_socket_rx_available(): one 16-bit Sn_RX_RSR read; stable => 2. */
    before = st.spi_transfers;
    CHECK_EQ(w5500_socket_rx_available(s, &n), W5500_OK);
    CHECK_EQ(st.spi_transfers - before, READ16_TXN);

    /* Idle w5500_poll(): one IR/IMR/SIR burst, Sn_SR, and PHYCFGR. */
    before = st.spi_transfers;
    CHECK_EQ(w5500_poll(h), W5500_OK);
    CHECK_EQ(st.spi_transfers - before, 3u);

    /* close() still works and balances the lock. */
    rc = w5500_socket_close(s);
    CHECK_EQ(rc, W5500_OK);
    w5500_deinit(h);
    CHECK_EQ(g_mock.lock_count, g_mock.unlock_count);

    if (g_failures == 0) {
        printf("OK: perf baseline spi_transfers=%lu bus_reads=%lu\n",
               (unsigned long)st.spi_transfers, (unsigned long)g_mock.bus_reads);
        return 0;
    }
    printf("%d check(s) FAILED\n", g_failures);
    return 1;
}
