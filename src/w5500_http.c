/**
 * @file w5500_http.c
 * @brief Minimal HTTP/1.x codec shared by the core layer and examples.
 */
#include <string.h>

#include "w5500_http.h"

#define HTTP_CRLF_CRLF "\r\n\r\n"

static const char *http_reason(uint16_t status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 500: return "Internal Server Error";
    default:  return "Status";
    }
}

static int http_name_eq(const uint8_t *p, uint16_t len, const char *name,
                        size_t nlen)
{
    size_t i;

    if ((size_t)len != nlen) {
        return 0;
    }
    for (i = 0u; i < nlen; i++) {
        uint8_t a = p[i];
        uint8_t b = (uint8_t)name[i];
        if (a >= 'A' && a <= 'Z') {
            a = (uint8_t)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (uint8_t)(b - 'A' + 'a');
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

const char *w5500_http_header_value(const uint8_t *headers, uint16_t len,
                              const char *name, uint16_t *value_len)
{
    size_t nlen;
    uint16_t off = 0u;

    if (headers == NULL || name == NULL) {
        return NULL;
    }
    nlen = strlen(name);

    while ((uint32_t)off < (uint32_t)len) {
        uint16_t line_end = off;
        uint16_t colon = 0u;
        uint8_t found = 0u;
        uint8_t has_crlf = 0u;

        while ((uint32_t)line_end + 1u < (uint32_t)len) {
            if (headers[line_end] == '\r' &&
                headers[line_end + 1u] == '\n') {
                has_crlf = 1u;
                break;
            }
            line_end++;
        }
        if (has_crlf == 0u) {
            line_end = len; /* last header line has no trailing CRLF here */
        }

        {
            uint16_t i;
            for (i = off; i < line_end; i++) {
                if (headers[i] == ':') {
                    colon = i;
                    found = 1u;
                    break;
                }
            }
        }
        if (found != 0u &&
            http_name_eq(headers + off, (uint16_t)(colon - off), name,
                         nlen)) {
            uint16_t vstart = (uint16_t)(colon + 1u);
            while (vstart < line_end &&
                   (headers[vstart] == ' ' || headers[vstart] == '\t')) {
                vstart++;
            }
            while (line_end > vstart &&
                   (headers[line_end - 1u] == ' ' ||
                    headers[line_end - 1u] == '\t')) {
                line_end--;
            }
            if (value_len != NULL) {
                *value_len = (uint16_t)(line_end - vstart);
            }
            return (const char *)(headers + vstart);
        }
        if (has_crlf == 0u) {
            break; /* last header consumed */
        }
        off = (uint16_t)(line_end + 2u);
    }
    return NULL;
}

int w5500_http_parse_response(const uint8_t *buf, uint16_t len,
                        w5500_http_response_t *out)
{
    uint16_t i;
    uint16_t sep = 0u;
    uint16_t status = 0u;
    uint8_t sep_found = 0u;
    uint16_t hdr_start;
    const char *cl;
    const char *te;
    uint16_t cl_len = 0u;
    uint16_t te_len = 0u;
    uint32_t content_len = 0u;
    int has_cl = 0;

    if (buf == NULL || out == NULL || len < 16u) {
        return -1;
    }
    /* Find the header/body separator; a partial response returns -1. */
    for (i = 0; (uint32_t)i + 4u <= (uint32_t)len; i++) {
        if (memcmp(buf + i, HTTP_CRLF_CRLF, 4u) == 0) {
            sep = i;
            sep_found = 1u;
            break;
        }
    }
    if (sep_found == 0u) {
        return -1;
    }
    if (memcmp(buf, "HTTP/1.", 7u) != 0 ||
        (buf[7] != '0' && buf[7] != '1') || buf[8] != ' ') {
        return -1;
    }
    {
        uint16_t p = 9u; /* first status digit (after "HTTP/1.x ") */
        uint16_t r;

        if (p + 3u > sep) {
            return -1;
        }
        for (; p < sep && buf[p] >= '0' && buf[p] <= '9'; p++) {
            if (p >= 12u) {
                return -1; /* status code has more than three digits */
            }
            status = (uint16_t)(status * 10u + (uint16_t)(buf[p] - '0'));
        }
        if (p != 12u || status == 0u) {
            return -1;
        }
        if (p < sep) {
            if (buf[p] != ' ') {
                return -1;
            }
            p++; /* skip the space before an optional reason phrase */
        }
        out->reason = (const char *)(buf + p);
        r = p;
        while (r < sep && buf[r] != '\r') {
            r++;
        }
        out->reason_len = (uint16_t)(r - p);
    }

    hdr_start = (uint16_t)(sep + 4u);
    out->status = status;
    out->headers = buf + 9u;
    out->headers_len = (uint16_t)(sep - 9u);

    te = w5500_http_header_value(buf + 9u, (uint16_t)(sep - 9u),
                                 "Transfer-Encoding", &te_len);
    if (te != NULL) {
        return -1; /* chunked/transfer-encoded bodies are out of scope */
    }
    (void)te_len;
    cl = w5500_http_header_value(buf + 9u, (uint16_t)(sep - 9u), "Content-Length",
                           &cl_len);
    has_cl = (cl != NULL);
    if (has_cl) {
        uint16_t k;
        if (cl_len == 0u) {
            return -1;
        }
        for (k = 0; k < cl_len; k++) {
            if (cl[k] < '0' || cl[k] > '9') {
                return -1;
            }
            content_len = content_len * 10u + (uint32_t)(cl[k] - '0');
            if (content_len > 0xFFFFu) {
                return -1;
            }
        }
    }

    out->body = buf + hdr_start;
    {
        uint16_t avail = (uint16_t)(len - hdr_start);
        if (has_cl && content_len < (uint32_t)avail) {
            out->body_len = (uint16_t)content_len;
            out->truncated = 0u;
        } else {
            out->body_len = avail;
            out->truncated =
                (uint8_t)((has_cl && content_len > (uint32_t)avail) ? 1u : 0u);
        }
    }
    return 0;
}

uint16_t w5500_http_build_get(uint8_t *buf, uint16_t cap, const char *path,
                        const char *host)
{
    static const char p1[] = "GET ";
    static const char p2[] = " HTTP/1.0\r\nHost: ";
    static const char p3[] = "\r\n\r\n";
    size_t lp;
    size_t lh;
    size_t total;
    uint16_t off = 0u;

    if (buf == NULL || path == NULL || host == NULL) {
        return 0u;
    }
    lp = strlen(path);
    lh = strlen(host);
    total = sizeof(p1) - 1u + lp + sizeof(p2) - 1u + lh +
            sizeof(p3) - 1u;
    if (total > cap) {
        return 0u;
    }
    memcpy(buf, p1, sizeof(p1) - 1u);
    off = (uint16_t)(sizeof(p1) - 1u);
    memcpy(buf + off, path, lp);
    off = (uint16_t)(off + lp);
    memcpy(buf + off, p2, sizeof(p2) - 1u);
    off = (uint16_t)(off + sizeof(p2) - 1u);
    memcpy(buf + off, host, lh);
    off = (uint16_t)(off + lh);
    memcpy(buf + off, p3, sizeof(p3) - 1u);
    return (uint16_t)(off + sizeof(p3) - 1u);
}

int w5500_http_parse_request_line(const uint8_t *buf, uint16_t len,
                            w5500_http_request_t *out)
{
    uint16_t method_end = 0u;
    uint16_t path_start;
    uint16_t path_end;

    if (buf == NULL || out == NULL || len < 12u) {
        return -1;
    }
    while (method_end < len && buf[method_end] != ' ') {
        method_end++;
    }
    if (method_end == 0u || method_end >= len) {
        return -1;
    }
    path_start = (uint16_t)(method_end + 1u);
    path_end = path_start;
    while (path_end < len && buf[path_end] != ' ') {
        path_end++;
    }
    if (path_end == path_start || path_end >= len) {
        return -1;
    }
    if ((uint32_t)path_end + 9u > (uint32_t)len) {
        return -1;
    }
    if (memcmp(buf + path_end, " HTTP/1.", 8u) != 0 ||
        (buf[path_end + 8u] != '0' && buf[path_end + 8u] != '1') ||
        method_end > 255u || (uint16_t)(path_end - path_start) > 255u) {
        return -1;
    }
    if ((uint32_t)path_end + 9u < (uint32_t)len &&
        buf[path_end + 9u] != '\r' && buf[path_end + 9u] != '\n') {
        return -1;
    }
    out->method = (const char *)buf;
    out->method_len = (uint8_t)method_end;
    out->path = (const char *)(buf + path_start);
    out->path_len = (uint8_t)(path_end - path_start);
    return 0;
}

uint16_t w5500_http_build_response(uint8_t *buf, uint16_t cap, uint16_t status,
                             const char *content_type,
                             const uint8_t *body, uint16_t body_len)
{
    static const char p1[] = "HTTP/1.0 ";
    static const char p2[] = "\r\nContent-Type: ";
    static const char p3[] = "\r\nContent-Length: ";
    static const char p4[] = "\r\n\r\n";
    const char *reason;
    size_t reason_len;
    size_t ct_len;
    size_t num_len = 1u;
    uint32_t v = body_len;
    size_t total;
    uint16_t off = 0u;

    if (buf == NULL || content_type == NULL || status == 0u ||
        status > 999u || (body_len != 0u && body == NULL)) {
        return 0u;
    }
    reason = http_reason(status);
    reason_len = strlen(reason);
    ct_len = strlen(content_type);
    while (v >= 10u) {
        num_len++;
        v /= 10u;
    }
    total = sizeof(p1) - 1u + 3u + 1u + reason_len + sizeof(p2) - 1u +
            ct_len + sizeof(p3) - 1u + num_len + sizeof(p4) - 1u + body_len;
    if (total > cap) {
        return 0u;
    }

    memcpy(buf, p1, sizeof(p1) - 1u);
    off = (uint16_t)(sizeof(p1) - 1u);
    buf[off++] = (uint8_t)('0' + (status / 100u) % 10u);
    buf[off++] = (uint8_t)('0' + (status / 10u) % 10u);
    buf[off++] = (uint8_t)('0' + status % 10u);
    buf[off++] = ' ';
    memcpy(buf + off, reason, reason_len);
    off = (uint16_t)(off + reason_len);
    memcpy(buf + off, p2, sizeof(p2) - 1u);
    off = (uint16_t)(off + sizeof(p2) - 1u);
    memcpy(buf + off, content_type, ct_len);
    off = (uint16_t)(off + ct_len);
    memcpy(buf + off, p3, sizeof(p3) - 1u);
    off = (uint16_t)(off + sizeof(p3) - 1u);

    {
        char digits[5];
        uint16_t n = 0u;
        uint32_t t = body_len;
        if (t == 0u) {
            digits[n++] = '0';
        } else {
            while (t != 0u) {
                digits[n++] = (char)('0' + t % 10u);
                t /= 10u;
            }
        }
        while (n != 0u) {
            buf[off++] = (uint8_t)digits[--n];
        }
    }
    memcpy(buf + off, p4, sizeof(p4) - 1u);
    off = (uint16_t)(off + sizeof(p4) - 1u);
    if (body_len != 0u) {
        memcpy(buf + off, body, body_len);
        off = (uint16_t)(off + body_len);
    }
    return off;
}
