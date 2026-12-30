/**
 * @file test_http.c
 * @brief Unit tests for the core HTTP codec (w5500_http.h).
 */
#include <stdio.h>
#include <string.h>

#include "w5500_http.h"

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

static void test_parse_response(void)
{
    static const uint8_t rsp[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 5\r\n"
        "\r\n"
        "hello";
    w5500_http_response_t out;

    CHECK_EQ(w5500_http_parse_response(rsp, sizeof(rsp) - 1u, &out), 0);
    CHECK_EQ(out.status, 200);
    CHECK_EQ(out.reason_len, 2);
    CHECK_EQ(memcmp(out.reason, "OK", 2), 0);
    CHECK_EQ(out.body_len, 5);
    CHECK_EQ(out.truncated, 0);
    CHECK_EQ(memcmp(out.body, "hello", 5), 0);
    {
        uint16_t vlen = 0u;
        const char *v = w5500_http_header_value(out.headers, out.headers_len,
                                          "Content-Length", &vlen);
        CHECK(v != NULL);
        CHECK_EQ(vlen, 1);
        CHECK_EQ(v != NULL && v[0] == '5', 1);
        v = w5500_http_header_value(out.headers, out.headers_len, "X-Nope", &vlen);
        CHECK(v == NULL);
        CHECK(w5500_http_header_value(out.headers, out.headers_len, NULL,
                                      &vlen) == NULL);
        CHECK(w5500_http_header_value(NULL, 0u, "Content-Length",
                                      &vlen) == NULL);
        v = w5500_http_header_value(out.headers, out.headers_len,
                                    "content-type", &vlen);
        CHECK(v != NULL);
        CHECK_EQ(vlen, 10);
        CHECK_EQ(v != NULL && memcmp(v, "text/plain", 10), 0);
    }
    /* Tab OWS is trimmed; header names are case-insensitive. */
    {
        static const uint8_t tab[] =
            "HTTP/1.1 200 OK\r\ncontent-length:\t 2 \r\n\r\nAB";
        CHECK_EQ(w5500_http_parse_response(tab, sizeof(tab) - 1u, &out), 0);
        CHECK_EQ(out.body_len, 2);
        CHECK_EQ(out.truncated, 0);
    }
}

static void test_parse_response_errors(void)
{
    static const uint8_t rsp[] =
        "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
    w5500_http_response_t out;

    CHECK_EQ(w5500_http_parse_response(rsp, sizeof(rsp) - 1u, &out), 0);
    CHECK_EQ(out.status, 404);
    CHECK_EQ(out.reason_len, 9);
    CHECK_EQ(out.body_len, 0);

    /* Truncated before the header terminator. */
    CHECK_EQ(w5500_http_parse_response(rsp, 20u, &out), -1);
    /* Bad protocol marker. */
    {
        uint8_t bad[sizeof(rsp)];
        memcpy(bad, rsp, sizeof(rsp));
        bad[1] = 'X';
        CHECK_EQ(w5500_http_parse_response(bad, sizeof(bad) - 1u, &out), -1);
    }
    /* Non-numeric Content-Length. */
    {
        static const uint8_t bad[] =
            "HTTP/1.0 200 OK\r\nContent-Length: xx\r\n\r\n";
        CHECK_EQ(w5500_http_parse_response(bad, sizeof(bad) - 1u, &out), -1);
    }
    /* Empty reason phrase is valid. */
    {
        static const uint8_t empty_reason[] = "HTTP/1.0 200\r\n\r\n";
        CHECK_EQ(w5500_http_parse_response(empty_reason,
                                           sizeof(empty_reason) - 1u, &out), 0);
        CHECK_EQ(out.status, 200);
        CHECK_EQ(out.reason_len, 0);
    }
    /* Chunked transfer encoding is rejected, not passed through as body. */
    {
        static const uint8_t chunked[] =
            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
            "5\r\nhello\r\n0\r\n\r\n";
        CHECK_EQ(w5500_http_parse_response(chunked, sizeof(chunked) - 1u,
                                           &out), -1);
    }
    /* Long reason phrases are not truncated to 8 bits. */
    {
        uint8_t long_reason[340];
        uint16_t k;
        memcpy(long_reason, "HTTP/1.1 200 ", 13u);
        for (k = 0; k < 300u; k++) {
            long_reason[13u + k] = 'R';
        }
        memcpy(long_reason + 313u, "\r\nContent-Length: 0\r\n\r\n", 23u);
        CHECK_EQ(w5500_http_parse_response(long_reason, 336u, &out), 0);
        CHECK_EQ(out.reason_len, 300u);
    }
    /* Overflowing or non-3-digit status and bad version digit. */
    {
        static const uint8_t ovf[] =
            "HTTP/1.1 0065537 OK\r\nContent-Length: 0\r\n\r\n";
        static const uint8_t long_status[] =
            "HTTP/1.1 1000 OK\r\nContent-Length: 0\r\n\r\n";
        static const uint8_t short_status[] =
            "HTTP/1.1 20 OK\r\nContent-Length: 0\r\n\r\n";
        static const uint8_t bad_ver[] =
            "HTTP/1.x 200 OK\r\nContent-Length: 0\r\n\r\n";
        CHECK_EQ(w5500_http_parse_response(ovf, sizeof(ovf) - 1u, &out), -1);
        CHECK_EQ(w5500_http_parse_response(long_status,
                                           sizeof(long_status) - 1u, &out), -1);
        CHECK_EQ(w5500_http_parse_response(short_status,
                                           sizeof(short_status) - 1u, &out), -1);
        CHECK_EQ(w5500_http_parse_response(bad_ver, sizeof(bad_ver) - 1u, &out),
                 -1);
    }
    CHECK_EQ(w5500_http_parse_response(NULL, sizeof(rsp), &out), -1);
    CHECK_EQ(w5500_http_parse_response(rsp, sizeof(rsp), NULL), -1);
}

static void test_parse_truncated_body(void)
{
    static const uint8_t rsp[] =
        "HTTP/1.0 200 OK\r\nContent-Length: 10\r\n\r\n1234";
    static const uint8_t extra[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nABHTTP/1.1 404 Nope\r\n\r\n";
    w5500_http_response_t out;

    CHECK_EQ(w5500_http_parse_response(rsp, sizeof(rsp) - 1u, &out), 0);
    CHECK_EQ(out.body_len, 4);
    CHECK_EQ(out.truncated, 1);
    CHECK_EQ(w5500_http_parse_response(extra, sizeof(extra) - 1u, &out), 0);
    CHECK_EQ(out.body_len, 2);
    CHECK_EQ(out.truncated, 0);
    CHECK_EQ(memcmp(out.body, "AB", 2), 0);
}

static void test_build_get(void)
{
    uint8_t buf[128];
    uint16_t n;

    n = w5500_http_build_get(buf, sizeof(buf), "/index.html", "example.com");
    CHECK_EQ(n, 47);
    CHECK_EQ(memcmp(buf, "GET /index.html HTTP/1.0\r\nHost: example.com\r\n\r\n",
                    n), 0);
    CHECK_EQ(w5500_http_build_get(buf, 10u, "/", "x"), 0); /* too small */
    CHECK_EQ(w5500_http_build_get(buf, sizeof(buf), NULL, "x"), 0);
    CHECK_EQ(w5500_http_build_get(buf, sizeof(buf), "/", NULL), 0);
    CHECK_EQ(w5500_http_build_get(NULL, sizeof(buf), "/", "x"), 0);
}

static void test_parse_request_line(void)
{
    static const uint8_t req[] = "GET /api/v1 HTTP/1.1\r\nHost: x\r\n\r\n";
    w5500_http_request_t out;

    CHECK_EQ(w5500_http_parse_request_line(req, sizeof(req) - 1u, &out), 0);
    CHECK_EQ(out.method_len, 3);
    CHECK_EQ(memcmp(out.method, "GET", 3), 0);
    CHECK_EQ(out.path_len, 7);
    CHECK_EQ(memcmp(out.path, "/api/v1", 7), 0);

    CHECK_EQ(w5500_http_parse_request_line((const uint8_t *)"GET /", 5u, &out), -1);
    CHECK_EQ(w5500_http_parse_request_line((const uint8_t *)" / HTTP/1.1\r\n", 12u,
                                     &out), -1);
    CHECK_EQ(w5500_http_parse_request_line((const uint8_t *)"GET / HTTP/1.", 13u,
                                     &out), -1);
    CHECK_EQ(w5500_http_parse_request_line((const uint8_t *)"GET / HTTP/1.z", 14u,
                                     &out), -1);
    CHECK_EQ(w5500_http_parse_request_line((const uint8_t *)"GET / HTTP/1.1x", 15u,
                                     &out), -1);
    CHECK_EQ(w5500_http_parse_request_line(NULL, sizeof(req), &out), -1);
    /* Lengths that do not fit the uint8_t fields are rejected. */
    {
        uint8_t big[300];
        uint16_t k;
        for (k = 0; k < 256u; k++) {
            big[k] = 'A';
        }
        memcpy(big + 256u, " / HTTP/1.1\r\n", 13u);
        CHECK_EQ(w5500_http_parse_request_line(big, 269u, &out), -1);
        big[0] = 'G'; big[1] = 'E'; big[2] = 'T'; big[3] = ' ';
        for (k = 4u; k < 260u; k++) {
            big[k] = '/';
        }
        memcpy(big + 260u, " HTTP/1.1\r\n", 12u);
        CHECK_EQ(w5500_http_parse_request_line(big, 272u, &out), -1);
    }
}

static void test_build_response(void)
{
    static const uint8_t body[] = "hello";
    uint8_t buf[160];
    uint16_t n;

    n = w5500_http_build_response(buf, sizeof(buf), 200, "text/plain", body, 5u);
    CHECK_EQ(n, 69);
    CHECK_EQ(memcmp(buf,
                    "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n"
                    "Content-Length: 5\r\n\r\nhello", n), 0);
    CHECK_EQ(w5500_http_build_response(buf, 10u, 200, "text/plain", body, 5u), 0);
    CHECK_EQ(w5500_http_build_response(buf, sizeof(buf), 200, NULL, body, 5u), 0);
    CHECK_EQ(w5500_http_build_response(buf, sizeof(buf), 200, "text/plain", NULL,
                                       5u), 0);
    CHECK_EQ(w5500_http_build_response(buf, sizeof(buf), 1000, "text/plain", body,
                                       5u), 0);
    CHECK_EQ(w5500_http_build_response(buf, sizeof(buf), 0, "text/plain", body,
                                       5u), 0);
}

int main(void)
{
    test_parse_response();
    test_parse_response_errors();
    test_parse_truncated_body();
    test_build_get();
    test_parse_request_line();
    test_build_response();

    if (g_failures == 0) {
        printf("OK: all http tests passed\n");
        return 0;
    }
    printf("%d check(s) FAILED\n", g_failures);
    return 1;
}
