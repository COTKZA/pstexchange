/*
 * In-memory EML / vCard / iCalendar serializer adapted from libpst's readpst.c.
 * Writes directly to a growable MemBuf (zero disk I/O, zero POSIX regex dependency)
 * and uses fast block Base64 encoding for attachments.
 */
#include "define.h"
#include "lzfu.h"
#include "eml_writer.h"

#ifdef __MINGW32__
#undef snprintf
#undef vsnprintf
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define C_TIME_SIZE        500
#define MIME_TYPE_DEFAULT  "application/octet-stream"
#define RFC822_MIME        "message/rfc822"
#define RTF_ATTACH_NAME    "rtf-body.rtf"
#define RTF_ATTACH_TYPE    "application/rtf"

static int ascii_strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        int la = (ca >= 'A' && ca <= 'Z') ? (ca + 32) : ca;
        int lb = (cb >= 'A' && cb <= 'Z') ? (cb + 32) : cb;
        if (la != lb) return la - lb;
        if (ca == '\0') return 0;
    }
    return 0;
}

static int ascii_strcasecmp(const char *a, const char *b) {
    while (*a || *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        int la = (ca >= 'A' && ca <= 'Z') ? (ca + 32) : ca;
        int lb = (cb >= 'A' && cb <= 'Z') ? (cb + 32) : cb;
        if (la != lb) return la - lb;
    }
    return 0;
}

static void remove_cr(char *c) {
    char *a = c, *b = c;
    while (*a != '\0') {
        *b = *a;
        if (*a != '\r') b++;
        a++;
    }
    *b = '\0';
}

static char *my_stristr(char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return NULL;
    char *x = haystack;
    const char *y = needle;
    char *z = NULL;
    while (*y != '\0' && *x != '\0') {
        unsigned char cx = (unsigned char)*x;
        unsigned char cy = (unsigned char)*y;
        int lx = (cx >= 'A' && cx <= 'Z') ? (cx + 32) : cx;
        int ly = (cy >= 'A' && cy <= 'Z') ? (cy + 32) : cy;
        if (lx == ly) {
            y++;
            if (!z) z = x;
        } else {
            if (z) {
                x = z; /* backtrack properly on partial prefix matches */
            }
            y = needle;
            z = NULL;
        }
        x++;
    }
    return (*y == '\0') ? z : NULL;
}

static char *quote_string(const char *inp) {
    size_t len = 0, extra = 0;
    for (const char *p = inp; *p; ++p) {
        if (*p == '\"' || *p == '\\') extra++;
        len++;
    }
    char *res = (char *)malloc(len + extra + 1);
    if (!res) return NULL;
    char *out = res;
    for (const char *p = inp; *p; ++p) {
        if (*p == '\"' || *p == '\\') *out++ = '\\';
        *out++ = *p;
    }
    *out = '\0';
    return res;
}

static int is_attribute_char(int8_t x) {
    if ((x >= 'A' && x <= 'Z') ||
        (x >= 'a' && x <= 'z') ||
        (x >= '0' && x <= '9')) {
        return 1;
    }
    switch (x) {
        case '!': case '#': case '$': case '&': case '+':
        case '-': case '.': case '^': case '_': case '`':
        case '|': case '~':
            return 1;
    }
    return 0;
}

static char *rfc2231_string(const char *inp) {
    static const char hex[] = "0123456789abcdef";
    size_t needs = 0, len = 0;
    for (const int8_t *x = (const int8_t *)inp; *x; ++x) {
        if (!is_attribute_char(*x)) needs++;
        len++;
    }
    char *buffer = (char *)malloc(len + 2 * needs + 16);
    if (!buffer) return NULL;
    memcpy(buffer, "utf-8''", 7);
    char *z = buffer + 7;
    const uint8_t *y = (const uint8_t *)inp;
    while (*y) {
        if (!is_attribute_char((int8_t)*y)) {
            *z++ = '%';
            *z++ = hex[(*y >> 4) & 0xF];
            *z++ = hex[*y & 0xF];
        } else {
            *z++ = (char)*y;
        }
        y++;
    }
    *z = '\0';
    return buffer;
}

static int header_match(const char *header, const char *field) {
    size_t n = strlen(field);
    if (ascii_strncasecmp(header, field, n) == 0) return 1;
    if (n > 0 && field[n - 1] == ' ' && ascii_strncasecmp(header, field, n - 1) == 0) {
        if (ascii_strncasecmp(header + n - 1, "\r\n\t", 3) == 0) return 1;
        if (ascii_strncasecmp(header + n - 1, "\r\n ", 3) == 0) return 1;
    }
    return 0;
}

static int header_is_reasonable(const char *header) {
    const char *c = header;
    if (!c) return 0;
    if (*c >= 'A' && *c <= 'Z') c++;
    else return 0;

    while (1) {
        if ((*c >= 'A' && *c <= 'Z') ||
            (*c >= 'a' && *c <= 'z') ||
            (*c >= '0' && *c <= '9') ||
            (*c == '-')) {
            c++;
        } else if (*c == ':') {
            c++;
            break;
        } else {
            return 0;
        }
    }

    while (1) {
        if ((*c >= 33 && *c <= 126) || (*c == ' ' || *c == '\t')) {
            c++;
        } else if (*c == '\r' && *(c + 1) == '\n') {
            c += 2;
            if (*c == ' ' || *c == '\t') c++;
            else return 1;
        } else {
            return 0;
        }
    }
}

static int valid_headers(const char *header) {
    if (!header) return 0;
    if (header_match(header, "Content-Language: ")) return 1;
    if (header_match(header, "Content-Type: ")) return 1;
    if (header_match(header, "DKIM-Signature: ")) return 1;
    if (header_match(header, "Date: ")) return 1;
    if (header_match(header, "Delivered-To: ")) return 1;
    if (header_match(header, "From: ")) return 1;
    if (header_match(header, "MIME-Version: ")) return 1;
    if (header_match(header, "Microsoft Mail Internet Headers")) return 1;
    if (header_match(header, "Received: ")) return 1;
    if (header_match(header, "Return-Path: ")) return 1;
    if (header_match(header, "Subject: ")) return 1;
    if (header_match(header, "To: ")) return 1;
    if (header_match(header, "User-Agent: ")) return 1;
    if (header_match(header, "X-ASG-Debug-ID: ")) return 1;
    if (header_match(header, "X-Barracuda-URL: ")) return 1;
    if (header_match(header, "X-x: ")) return 1;
    if (header_is_reasonable(header)) return 1;
    return 0;
}

static void header_has_field(char *header, const char *field, int *flag) {
    if (my_stristr(header, field) ||
        (ascii_strncasecmp(header, field + 1, strlen(field) - 1) == 0)) {
        *flag = 1;
    }
}

static char *header_get_field(char *header, const char *field) {
    char *t = my_stristr(header, field);
    if (!t && ascii_strncasecmp(header, field + 1, strlen(field) - 1) == 0) {
        t = header;
    }
    return t;
}

static char *header_end_field(char *field) {
    char *e = strchr(field + 1, '\n');
    while (e && (e[1] == ' ' || e[1] == '\t')) {
        e = strchr(e + 1, '\n');
    }
    return e;
}

static void header_get_subfield(char *field, const char *subfield, char *out, size_t out_sz) {
    if (!field) return;
    char search[64];
    snprintf(search, sizeof(search), " %s=", subfield);
    field++;
    char *n = header_end_field(field);
    char *s = my_stristr(field, search);
    if (n && s && (s < n)) {
        char *e, *f;
        s += strlen(search);
        if (*s == '"') {
            s++;
            e = strchr(s, '"');
        } else {
            e = strchr(s, ';');
            f = strchr(s, '\n');
            if (e && f && (f < e)) e = f;
        }
        if (!e || (e > n)) e = n;
        char save = *e;
        *e = '\0';
        snprintf(out, out_sz, "%s", s);
        *e = save;
    }
}

static void header_strip_field(char *header, const char *field) {
    char *t;
    while ((t = header_get_field(header, field))) {
        char *e = header_end_field(t);
        if (e) {
            if (t == header) e++;
            memmove(t, e, strlen(e) + 1);
        } else {
            *t = '\0';
        }
    }
}

static int test_base64(const char *body, size_t len) {
    const uint8_t *b = (const uint8_t *)body;
    while (len--) {
        if ((*b < 32) && (*b != 9) && (*b != 10)) {
            return 1;
        }
        b++;
    }
    return 0;
}

/*
 * Fast, zero-regex replacement for readpst's `<meta[^>]*content="[^>]*charset=([^>";]*)["';]`.
 */
static void find_html_charset(char *html, char *charset, size_t charsetlen) {
    if (!html || !charset || charsetlen < 2) return;
    char *p = html;
    while ((p = my_stristr(p, "<meta")) != NULL) {
        char *gt = strchr(p, '>');
        if (!gt) break;
        char saved_gt = *gt;
        *gt = '\0';
        char *cnt = my_stristr(p, "content=");
        if (cnt) {
            char *cs = my_stristr(cnt, "charset=");
            if (cs) {
                cs += 8;
                while (*cs == ' ' || *cs == '\t' || *cs == '"' || *cs == '\'') cs++;
                char *end = cs;
                while (*end && *end != '"' && *end != '\'' && *end != ';' &&
                       *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n') {
                    end++;
                }
                size_t clen = (size_t)(end - cs);
                if (clen > 0 && clen < charsetlen) {
                    memcpy(charset, cs, clen);
                    charset[clen] = '\0';
                    *gt = saved_gt;
                    return;
                }
            }
        }
        *gt = saved_gt;
        p = gt + 1;
    }
}

static void find_rfc822_headers(char **extra_mime_headers) {
    char *headers = *extra_mime_headers;
    if (!headers) return;
    char *temp;
    while ((temp = strstr(headers, "\n\n"))) {
        temp[1] = '\0';
        char *t = header_get_field(headers, "\nContent-Type:");
        if (t) {
            t++;
            char *n = strchr(t, '\n');
            char *s = strstr(t, ": ");
            char *e = strchr(t, ';');
            if (!e || (n && e > n)) e = n;
            if (s && e && (s < e)) {
                s += 2;
                if (ascii_strncasecmp(s, RFC822_MIME, (size_t)(e - s)) == 0 &&
                    (size_t)(e - s) == strlen(RFC822_MIME)) {
                    headers = temp + 2;
                    break;
                }
            }
        }
        headers = temp + 2;
    }
    *extra_mime_headers = headers;
}

static void write_body_part(MemBuf *mb,
                            pst_string *body,
                            const char *mime,
                            const char *charset,
                            const char *boundary,
                            int prefer_utf8) {
    remove_cr(body->str);
    size_t body_len = strlen(body->str);

    if (body->is_utf8 && ascii_strcasecmp("utf-8", charset) != 0) {
        if (prefer_utf8) {
            charset = "utf-8";
        } else {
            pst_vbuf *newer = pst_vballoc(2);
            size_t rc = pst_vb_utf8to8bit(newer, body->str, (int)body_len, charset);
            if (rc == (size_t)-1) {
                free(newer->b);
                charset = "utf-8";
            } else {
                pst_vbgrow(newer, 1);
                newer->b[newer->dlen] = '\0';
                free(body->str);
                body->str = newer->b;
                body_len = newer->dlen;
            }
            free(newer);
        }
    }

    int is_b64 = test_base64(body->str, body_len);
    mb_printf(mb, "\n--%s\n", boundary);
    mb_printf(mb, "Content-Type: %s; charset=\"%s\"\n", mime, charset);
    if (is_b64) {
        mb_puts(mb, "Content-Transfer-Encoding: base64\n");
    }
    mb_putc(mb, '\n');

    if (is_b64) {
        mb_append_base64(mb, (const uint8_t *)body->str, body_len);
        mb_putc(mb, '\n');
    } else {
        mb_write(mb, body->str, body_len);
    }
}

static int write_extra_categories(MemBuf *mb, pst_item *item) {
    char *result = NULL;
    size_t resultlen = 0;
    pst_item_extra_field *ef = item->extra_fields;
    const char *fmt = "CATEGORIES:%s";
    int started = 0;
    while (ef) {
        if (ef->field_name && strcmp(ef->field_name, "Keywords") == 0 && ef->value) {
            mb_printf(mb, fmt, pst_rfc2426_escape(ef->value, &result, &resultlen));
            fmt = ", %s";
            started = 1;
        }
        ef = ef->next;
    }
    if (started) mb_putc(mb, '\n');
    free(result);
    return started;
}

static void write_appointment(MemBuf *mb, pst_item *item) {
    char *result = NULL;
    size_t resultlen = 0;
    char time_buffer[32];
    pst_item_appointment *appointment = item->appointment;

    pst_convert_utf8_null(item, &item->subject);
    pst_convert_utf8_null(item, &item->body);
    if (appointment) pst_convert_utf8_null(item, &appointment->location);

    mb_printf(mb, "UID:%#" PRIx64 "\n", item->block_id);
    if (item->create_date)
        mb_printf(mb, "DTSTAMP:%s\n", pst_rfc2445_datetime_format(item->create_date, sizeof(time_buffer), time_buffer));
    else
        mb_printf(mb, "DTSTAMP:%s\n", pst_rfc2445_datetime_format_now(sizeof(time_buffer), time_buffer));
    if (item->create_date)
        mb_printf(mb, "CREATED:%s\n", pst_rfc2445_datetime_format(item->create_date, sizeof(time_buffer), time_buffer));
    if (item->modify_date)
        mb_printf(mb, "LAST-MOD:%s\n", pst_rfc2445_datetime_format(item->modify_date, sizeof(time_buffer), time_buffer));
    if (item->subject.str)
        mb_printf(mb, "SUMMARY:%s\n", pst_rfc2426_escape(item->subject.str, &result, &resultlen));
    if (item->body.str)
        mb_printf(mb, "DESCRIPTION:%s\n", pst_rfc2426_escape(item->body.str, &result, &resultlen));
    if (appointment && appointment->start)
        mb_printf(mb, "DTSTART;VALUE=DATE-TIME:%s\n", pst_rfc2445_datetime_format(appointment->start, sizeof(time_buffer), time_buffer));
    if (appointment && appointment->end)
        mb_printf(mb, "DTEND;VALUE=DATE-TIME:%s\n", pst_rfc2445_datetime_format(appointment->end, sizeof(time_buffer), time_buffer));
    if (appointment && appointment->location.str)
        mb_printf(mb, "LOCATION:%s\n", pst_rfc2426_escape(appointment->location.str, &result, &resultlen));
    if (appointment) {
        switch (appointment->showas) {
            case PST_FREEBUSY_TENTATIVE:
                mb_puts(mb, "STATUS:TENTATIVE\n");
                break;
            case PST_FREEBUSY_FREE:
                mb_puts(mb, "TRANSP:TRANSPARENT\nSTATUS:CONFIRMED\n");
                break;
            case PST_FREEBUSY_BUSY:
            case PST_FREEBUSY_OUT_OF_OFFICE:
                mb_puts(mb, "STATUS:CONFIRMED\n");
                break;
        }
        if (appointment->is_recurring) {
            static const char *rules[] = {"DAILY", "WEEKLY", "MONTHLY", "YEARLY"};
            static const char *days[]  = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
            pst_recurrence *rdata = pst_convert_recurrence(appointment);
            if (rdata && rdata->type < 4) {
                mb_printf(mb, "RRULE:FREQ=%s", rules[rdata->type]);
                if (rdata->count) mb_printf(mb, ";COUNT=%" PRIu32, rdata->count);
                if (rdata->interval != 1 && rdata->interval) mb_printf(mb, ";INTERVAL=%" PRIu32, rdata->interval);
                if (rdata->dayofmonth) mb_printf(mb, ";BYMONTHDAY=%" PRIu32, rdata->dayofmonth);
                if (rdata->monthofyear) mb_printf(mb, ";BYMONTH=%" PRIu32, rdata->monthofyear);
                if (rdata->position) mb_printf(mb, ";BYSETPOS=%" PRIu32, rdata->position);
                if (rdata->bydaymask) {
                    int empty = 1;
                    for (int i = 0; i < 7; ++i) {
                        if (rdata->bydaymask & (1 << i)) {
                            mb_printf(mb, "%s%s", empty ? ";BYDAY=" : ";", days[i]);
                            empty = 0;
                        }
                    }
                }
                mb_putc(mb, '\n');
            }
            if (rdata) pst_free_recurrence(rdata);
        }
        switch (appointment->label) {
            case PST_APP_LABEL_NONE:
                if (!write_extra_categories(mb, item)) mb_puts(mb, "CATEGORIES:NONE\n");
                break;
            case PST_APP_LABEL_IMPORTANT:    mb_puts(mb, "CATEGORIES:IMPORTANT\n"); break;
            case PST_APP_LABEL_BUSINESS:     mb_puts(mb, "CATEGORIES:BUSINESS\n"); break;
            case PST_APP_LABEL_PERSONAL:     mb_puts(mb, "CATEGORIES:PERSONAL\n"); break;
            case PST_APP_LABEL_VACATION:     mb_puts(mb, "CATEGORIES:VACATION\n"); break;
            case PST_APP_LABEL_MUST_ATTEND:  mb_puts(mb, "CATEGORIES:MUST-ATTEND\n"); break;
            case PST_APP_LABEL_TRAVEL_REQ:   mb_puts(mb, "CATEGORIES:TRAVEL-REQUIRED\n"); break;
            case PST_APP_LABEL_NEEDS_PREP:   mb_puts(mb, "CATEGORIES:NEEDS-PREPARATION\n"); break;
            case PST_APP_LABEL_BIRTHDAY:     mb_puts(mb, "CATEGORIES:BIRTHDAY\n"); break;
            case PST_APP_LABEL_ANNIVERSARY:  mb_puts(mb, "CATEGORIES:ANNIVERSARY\n"); break;
            case PST_APP_LABEL_PHONE_CALL:   mb_puts(mb, "CATEGORIES:PHONE-CALL\n"); break;
        }
        if (appointment->alarm && appointment->alarm_minutes >= 0 && appointment->alarm_minutes < 1440) {
            mb_printf(mb, "BEGIN:VALARM\nTRIGGER:-PT%" PRId32 "M\nACTION:DISPLAY\nDESCRIPTION:Reminder\nEND:VALARM\n",
                      appointment->alarm_minutes);
        }
    }
    mb_puts(mb, "END:VEVENT\n");
    free(result);
}

static void write_schedule_part_data(MemBuf *mb, pst_item *item, const char *sender, const char *method) {
    mb_printf(mb, "BEGIN:VCALENDAR\nVERSION:2.0\nPRODID:LibPST v%s\n", VERSION);
    if (method) mb_printf(mb, "METHOD:%s\n", method);
    mb_puts(mb, "BEGIN:VEVENT\n");
    if (sender && item->email) {
        if (item->email->outlook_sender_name.str) {
            mb_printf(mb, "ORGANIZER;CN=\"%s\":MAILTO:%s\n", item->email->outlook_sender_name.str, sender);
        } else {
            mb_printf(mb, "ORGANIZER;CN=\"\":MAILTO:%s\n", sender);
        }
    }
    write_appointment(mb, item);
    mb_puts(mb, "END:VCALENDAR\n");
}

static void write_schedule_part(MemBuf *mb, pst_item *item, const char *sender, const char *boundary) {
    if (!item->appointment) return;
    const char *method = "REQUEST";
    char fname[32];

    mb_printf(mb, "\n--%s\n", boundary);
    mb_printf(mb, "Content-Type: text/calendar; method=\"%s\"; charset=\"utf-8\"\n\n", method);
    write_schedule_part_data(mb, item, sender, method);
    mb_putc(mb, '\n');

    snprintf(fname, sizeof(fname), "i%" PRIu64 ".ics", item->block_id);
    mb_printf(mb, "\n--%s\n", boundary);
    mb_printf(mb, "Content-Type: text/calendar; charset=\"utf-8\"; name=\"%s\"\n", fname);
    mb_printf(mb, "Content-Disposition: attachment; filename=\"%s\"\n\n", fname);
    write_schedule_part_data(mb, item, sender, method);
    mb_putc(mb, '\n');
}

static void write_inline_attachment(MemBuf *mb, pst_item_attach *attach, const char *boundary, pst_file *pst) {
    if (!attach->data.data) {
        pst_index_ll *ptr = pst_getID(pst, attach->i_id);
        if (!ptr) return;
    }

    mb_printf(mb, "\n--%s\n", boundary);
    mb_printf(mb, "Content-Type: %s\n", attach->mimetype.str ? attach->mimetype.str : MIME_TYPE_DEFAULT);
    mb_puts(mb, "Content-Transfer-Encoding: base64\n");

    if (attach->content_id.str) {
        mb_printf(mb, "Content-ID: <%s>\n", attach->content_id.str);
    }

    if (attach->filename2.str) {
        char *escaped = quote_string(attach->filename2.str);
        char *rfc2231 = rfc2231_string(attach->filename2.str);
        mb_printf(mb, "Content-Disposition: attachment; \n        filename*=%s;\n", rfc2231 ? rfc2231 : "");
        mb_printf(mb, "        filename=\"%s\"\n\n", escaped ? escaped : "");
        free(rfc2231);
        free(escaped);
    } else if (attach->filename1.str) {
        mb_printf(mb, "Content-Disposition: attachment; filename=\"%s\"\n\n", attach->filename1.str);
    } else {
        mb_puts(mb, "Content-Disposition: inline\n\n");
    }

    pst_binary bin = pst_attach_to_mem(pst, attach);
    if (bin.data && bin.size > 0) {
        mb_append_base64(mb, (const uint8_t *)bin.data, bin.size);
    }
    free(bin.data);
    mb_puts(mb, "\n\n");
}

static void write_normal_email(MemBuf *mb,
                               pst_item *item,
                               pst_file *pst,
                               const EmlWriterOpts *opts,
                               int embedding,
                               char **extra_mime_headers);

static void write_embedded_message(MemBuf *mb,
                                   pst_item_attach *attach,
                                   const char *boundary,
                                   pst_file *pf,
                                   const EmlWriterOpts *opts,
                                   char **extra_mime_headers) {
    pst_index_ll *ptr = pst_getID(pf, attach->i_id);
    pst_desc_tree d_ptr;
    memset(&d_ptr, 0, sizeof(d_ptr));
    d_ptr.desc = ptr;

    pst_item *item = pst_parse_item(pf, &d_ptr, attach->id2_head);
    if (!item) return;
    if (item->email) {
        mb_printf(mb, "\n--%s\n", boundary);
        mb_printf(mb, "Content-Type: %s\n\n", attach->mimetype.str ? attach->mimetype.str : RFC822_MIME);
        write_normal_email(mb, item, pf, opts, 1, extra_mime_headers);
    }
    pst_freeItem(item);
}

static void write_normal_email(MemBuf *mb,
                               pst_item *item,
                               pst_file *pst,
                               const EmlWriterOpts *opts,
                               int embedding,
                               char **extra_mime_headers) {
    char boundary[64];
    char altboundary[72];
    const char *altboundaryp = NULL;
    char body_charset[32];
    char buffer_charset[32];
    char body_report[64];
    char sender[64];
    int sender_known = 0;
    time_t em_time = 0;
    char *headers = NULL;
    int has_from = 0, has_subject = 0, has_to = 0, has_cc = 0, has_date = 0, has_msgid = 0;

    pst_convert_utf8_null(item, &item->email->header);
    headers = valid_headers(item->email->header.str) ? item->email->header.str :
              valid_headers(*extra_mime_headers)     ? *extra_mime_headers     :
              NULL;

    strncpy(body_charset, pst_default_charset(item, sizeof(buffer_charset), buffer_charset), sizeof(body_charset) - 1);
    body_charset[sizeof(body_charset) - 1] = '\0';
    strncpy(body_report, "delivery-status", sizeof(body_report) - 1);
    body_report[sizeof(body_report) - 1] = '\0';

    pst_convert_utf8(item, &item->email->sender_address);
    const char *sender_src = "MAILER-DAEMON";
    if (item->email->sender_address.str && strchr(item->email->sender_address.str, '@')) {
        sender_src = item->email->sender_address.str;
        sender_known = 1;
    }
    strncpy(sender, sender_src, sizeof(sender) - 1);
    sender[sizeof(sender) - 1] = '\0';

    if (item->email->sent_date) {
        em_time = pst_fileTimeToUnixTime(item->email->sent_date);
    }

    snprintf(boundary, sizeof(boundary), "--boundary-LibPST-iamunique-%" PRIu64 "_-_-", item->block_id);
    snprintf(altboundary, sizeof(altboundary), "alt-%s", boundary);

    if (headers) {
        remove_cr(headers);
        char *temp = strstr(headers, "\n\n");
        if (temp) {
            temp[1] = '\0';
            if (!*extra_mime_headers) *extra_mime_headers = temp + 2;
        }

        header_has_field(headers, "\nFrom:",       &has_from);
        header_has_field(headers, "\nTo:",         &has_to);
        header_has_field(headers, "\nSubject:",    &has_subject);
        header_has_field(headers, "\nDate:",       &has_date);
        header_has_field(headers, "\nCC:",         &has_cc);
        header_has_field(headers, "\nMessage-Id:", &has_msgid);

        char *t = header_get_field(headers, "\nContent-Type:");
        header_get_subfield(t, "charset", body_charset, sizeof(body_charset));
        header_get_subfield(t, "report-type", body_report, sizeof(body_report));

        if (!sender_known) {
            t = header_get_field(headers, "\nFrom:");
            if (t) {
                t++;
                char *n = strchr(t, '\n');
                char *s = strchr(t, '<');
                char *e = strchr(t, '>');
                if (s && e && n && (s < e) && (e < n)) {
                    char save = *e;
                    *e = '\0';
                    snprintf(sender, sizeof(sender), "%s", s + 1);
                    *e = save;
                }
            }
        }

        header_strip_field(headers, "\nMicrosoft Mail Internet Headers");
        header_strip_field(headers, "\nMIME-Version:");
        header_strip_field(headers, "\nContent-Type:");
        header_strip_field(headers, "\nContent-Transfer-Encoding:");
        header_strip_field(headers, "\nContent-class:");
        header_strip_field(headers, "\nX-MimeOLE:");
        header_strip_field(headers, "\nX-From_:");
    }

    if (item->subject.str) {
        pst_convert_utf8(item, &item->subject);
    }

    /* NOTE: In EML (separate) mode we never emit mbox "From " separator (unless embedded == 0 in mbox). */
    (void)embedding;

    if (headers) {
        size_t len = strlen(headers);
        if (len > 0) {
            mb_write(mb, headers, len);
            if (headers[len - 1] != '\n') mb_putc(mb, '\n');
        }
    }

    if ((item->flags & PST_FLAG_READ) == PST_FLAG_READ) {
        mb_puts(mb, "Status: RO\n");
    }

    if (!has_from) {
        if (item->email->outlook_sender_name.str) {
            pst_rfc2047(item, &item->email->outlook_sender_name, 1);
            mb_printf(mb, "From: %s <%s>\n", item->email->outlook_sender_name.str, sender);
        } else {
            mb_printf(mb, "From: <%s>\n", sender);
        }
    }

    if (!has_subject) {
        if (item->subject.str) {
            pst_rfc2047(item, &item->subject, 0);
            mb_printf(mb, "Subject: %s\n", item->subject.str);
        } else {
            mb_puts(mb, "Subject: \n");
        }
    }

    if (!has_to && item->email->sentto_address.str) {
        pst_rfc2047(item, &item->email->sentto_address, 0);
        mb_printf(mb, "To: %s\n", item->email->sentto_address.str);
    }

    if (!has_cc && item->email->cc_address.str) {
        pst_rfc2047(item, &item->email->cc_address, 0);
        mb_printf(mb, "Cc: %s\n", item->email->cc_address.str);
    }

    if (!has_date && item->email->sent_date) {
        char dt_buf[C_TIME_SIZE];
        struct tm stm;
        if (gmtime_r(&em_time, &stm)) {
            strftime(dt_buf, sizeof(dt_buf), "%a, %d %b %Y %H:%M:%S +0000", &stm);
            mb_printf(mb, "Date: %s\n", dt_buf);
        }
    }

    if (!has_msgid && item->email->messageid.str) {
        pst_convert_utf8(item, &item->email->messageid);
        mb_printf(mb, "Message-Id: %s\n", item->email->messageid.str);
    }

    pst_convert_utf8_null(item, &item->email->sender_address);
    if (item->email->sender_address.str && !strchr(item->email->sender_address.str, '@') &&
        strcmp(item->email->sender_address.str, ".") != 0 &&
        strlen(item->email->sender_address.str) > 0) {
        mb_printf(mb, "X-libpst-forensic-sender: %s\n", item->email->sender_address.str);
    }

    if (item->email->bcc_address.str) {
        pst_convert_utf8(item, &item->email->bcc_address);
        mb_printf(mb, "X-libpst-forensic-bcc: %s\n", item->email->bcc_address.str);
    }

    mb_puts(mb, "MIME-Version: 1.0\n");
    if (item->type == PST_TYPE_REPORT) {
        mb_printf(mb, "Content-Type: multipart/report; report-type=%s;\n\tboundary=\"%s\"\n\n", body_report, boundary);
    } else {
        mb_printf(mb, "Content-Type: multipart/mixed;\n\tboundary=\"%s\"\n\n", boundary);
    }

    if (item->type == PST_TYPE_REPORT && item->email->report_text.str) {
        write_body_part(mb, &item->email->report_text, "text/plain", body_charset, boundary, opts->prefer_utf8);
        mb_putc(mb, '\n');
    }

    if (item->body.str && item->email->htmlbody.str) {
        mb_printf(mb, "\n--%s\n", boundary);
        mb_printf(mb, "Content-Type: multipart/alternative;\n\tboundary=\"%s\"\n", altboundary);
        altboundaryp = altboundary;
    } else {
        altboundaryp = boundary;
    }

    if (item->body.str) {
        write_body_part(mb, &item->body, "text/plain", body_charset, altboundaryp, opts->prefer_utf8);
    }

    if (item->email->htmlbody.str) {
        find_html_charset(item->email->htmlbody.str, body_charset, sizeof(body_charset));
        write_body_part(mb, &item->email->htmlbody, "text/html", body_charset, altboundaryp, opts->prefer_utf8);
    }

    if (item->body.str && item->email->htmlbody.str) {
        mb_printf(mb, "\n--%s--\n", altboundary);
    }

    if (item->email->rtf_compressed.data && opts->save_rtf_body) {
        pst_item_attach *attach = (pst_item_attach *)pst_malloc(sizeof(pst_item_attach));
        memset(attach, 0, sizeof(pst_item_attach));
        attach->next = item->attach;
        item->attach = attach;
        attach->data.data         = pst_lzfu_decompress(item->email->rtf_compressed.data,
                                                        (uint32_t)item->email->rtf_compressed.size,
                                                        &attach->data.size);
        attach->filename2.str     = strdup(RTF_ATTACH_NAME);
        attach->filename2.is_utf8 = 1;
        attach->mimetype.str      = strdup(RTF_ATTACH_TYPE);
        attach->mimetype.is_utf8  = 1;
    }

    if (item->email->encrypted_body.data) {
        pst_item_attach *attach = (pst_item_attach *)pst_malloc(sizeof(pst_item_attach));
        memset(attach, 0, sizeof(pst_item_attach));
        attach->next = item->attach;
        item->attach = attach;
        attach->data.data = item->email->encrypted_body.data;
        attach->data.size = item->email->encrypted_body.size;
        item->email->encrypted_body.data = NULL;
    }

    if (item->email->encrypted_htmlbody.data) {
        pst_item_attach *attach = (pst_item_attach *)pst_malloc(sizeof(pst_item_attach));
        memset(attach, 0, sizeof(pst_item_attach));
        attach->next = item->attach;
        item->attach = attach;
        attach->data.data = item->email->encrypted_htmlbody.data;
        attach->data.size = item->email->encrypted_htmlbody.size;
        item->email->encrypted_htmlbody.data = NULL;
    }

    if (item->type == PST_TYPE_SCHEDULE) {
        write_schedule_part(mb, item, sender, boundary);
    }

    for (pst_item_attach *attach = item->attach; attach; attach = attach->next) {
        pst_convert_utf8_null(item, &attach->filename1);
        pst_convert_utf8_null(item, &attach->filename2);
        pst_convert_utf8_null(item, &attach->mimetype);
        if (attach->method == PST_ATTACH_EMBEDDED) {
            if (attach->mimetype.str) free(attach->mimetype.str);
            attach->mimetype.str = strdup(RFC822_MIME);
            attach->mimetype.is_utf8 = 1;
            find_rfc822_headers(extra_mime_headers);
            write_embedded_message(mb, attach, boundary, pst, opts, extra_mime_headers);
        } else if (attach->data.data || attach->i_id) {
            write_inline_attachment(mb, attach, boundary, pst);
        }
    }

    mb_printf(mb, "\n--%s--\n\n", boundary);
}

static void write_vcard(MemBuf *mb, pst_item *item, pst_item_contact *contact) {
    char *result = NULL;
    size_t resultlen = 0;
    char time_buffer[32];

    pst_convert_utf8_null(item, &item->comment);
    pst_convert_utf8_null(item, &contact->fullname);
    pst_convert_utf8_null(item, &contact->surname);
    pst_convert_utf8_null(item, &contact->first_name);
    pst_convert_utf8_null(item, &contact->middle_name);
    pst_convert_utf8_null(item, &contact->display_name_prefix);
    pst_convert_utf8_null(item, &contact->suffix);
    pst_convert_utf8_null(item, &contact->nickname);
    pst_convert_utf8_null(item, &contact->address1);
    pst_convert_utf8_null(item, &contact->address2);
    pst_convert_utf8_null(item, &contact->address3);
    pst_convert_utf8_null(item, &contact->home_po_box);
    pst_convert_utf8_null(item, &contact->home_street);
    pst_convert_utf8_null(item, &contact->home_city);
    pst_convert_utf8_null(item, &contact->home_state);
    pst_convert_utf8_null(item, &contact->home_postal_code);
    pst_convert_utf8_null(item, &contact->home_country);
    pst_convert_utf8_null(item, &contact->home_address);
    pst_convert_utf8_null(item, &contact->business_po_box);
    pst_convert_utf8_null(item, &contact->business_street);
    pst_convert_utf8_null(item, &contact->business_city);
    pst_convert_utf8_null(item, &contact->business_state);
    pst_convert_utf8_null(item, &contact->business_postal_code);
    pst_convert_utf8_null(item, &contact->business_country);
    pst_convert_utf8_null(item, &contact->business_address);
    pst_convert_utf8_null(item, &contact->other_po_box);
    pst_convert_utf8_null(item, &contact->other_street);
    pst_convert_utf8_null(item, &contact->other_city);
    pst_convert_utf8_null(item, &contact->other_state);
    pst_convert_utf8_null(item, &contact->other_postal_code);
    pst_convert_utf8_null(item, &contact->other_country);
    pst_convert_utf8_null(item, &contact->other_address);
    pst_convert_utf8_null(item, &contact->business_fax);
    pst_convert_utf8_null(item, &contact->business_phone);
    pst_convert_utf8_null(item, &contact->business_phone2);
    pst_convert_utf8_null(item, &contact->car_phone);
    pst_convert_utf8_null(item, &contact->home_fax);
    pst_convert_utf8_null(item, &contact->home_phone);
    pst_convert_utf8_null(item, &contact->home_phone2);
    pst_convert_utf8_null(item, &contact->isdn_phone);
    pst_convert_utf8_null(item, &contact->mobile_phone);
    pst_convert_utf8_null(item, &contact->other_phone);
    pst_convert_utf8_null(item, &contact->pager_phone);
    pst_convert_utf8_null(item, &contact->primary_fax);
    pst_convert_utf8_null(item, &contact->primary_phone);
    pst_convert_utf8_null(item, &contact->radio_phone);
    pst_convert_utf8_null(item, &contact->telex);
    pst_convert_utf8_null(item, &contact->job_title);
    pst_convert_utf8_null(item, &contact->profession);
    pst_convert_utf8_null(item, &contact->assistant_name);
    pst_convert_utf8_null(item, &contact->assistant_phone);
    pst_convert_utf8_null(item, &contact->company_name);
    pst_convert_utf8_null(item, &item->body);

    mb_puts(mb, "BEGIN:VCARD\n");
    mb_printf(mb, "FN:%s\n", contact->fullname.str ? pst_rfc2426_escape(contact->fullname.str, &result, &resultlen) : "");
    mb_printf(mb, "N:%s;",   contact->surname.str             ? pst_rfc2426_escape(contact->surname.str, &result, &resultlen) : "");
    mb_printf(mb, "%s;",     contact->first_name.str          ? pst_rfc2426_escape(contact->first_name.str, &result, &resultlen) : "");
    mb_printf(mb, "%s;",     contact->middle_name.str         ? pst_rfc2426_escape(contact->middle_name.str, &result, &resultlen) : "");
    mb_printf(mb, "%s;",     contact->display_name_prefix.str ? pst_rfc2426_escape(contact->display_name_prefix.str, &result, &resultlen) : "");
    mb_printf(mb, "%s\n",    contact->suffix.str              ? pst_rfc2426_escape(contact->suffix.str, &result, &resultlen) : "");

    if (contact->nickname.str) mb_printf(mb, "NICKNAME:%s\n", pst_rfc2426_escape(contact->nickname.str, &result, &resultlen));
    if (contact->address1.str) mb_printf(mb, "EMAIL:%s\n", pst_rfc2426_escape(contact->address1.str, &result, &resultlen));
    if (contact->address2.str) mb_printf(mb, "EMAIL:%s\n", pst_rfc2426_escape(contact->address2.str, &result, &resultlen));
    if (contact->address3.str) mb_printf(mb, "EMAIL:%s\n", pst_rfc2426_escape(contact->address3.str, &result, &resultlen));
    if (contact->birthday)     mb_printf(mb, "BDAY:%s\n", pst_rfc2425_datetime_format(contact->birthday, sizeof(time_buffer), time_buffer));

    if (contact->home_address.str) {
        mb_printf(mb, "ADR;TYPE=home:%s;", contact->home_po_box.str      ? pst_rfc2426_escape(contact->home_po_box.str, &result, &resultlen) : "");
        mb_puts(mb, ";");
        mb_printf(mb, "%s;",               contact->home_street.str      ? pst_rfc2426_escape(contact->home_street.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->home_city.str        ? pst_rfc2426_escape(contact->home_city.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->home_state.str       ? pst_rfc2426_escape(contact->home_state.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->home_postal_code.str ? pst_rfc2426_escape(contact->home_postal_code.str, &result, &resultlen) : "");
        mb_printf(mb, "%s\n",              contact->home_country.str     ? pst_rfc2426_escape(contact->home_country.str, &result, &resultlen) : "");
        mb_printf(mb, "LABEL;TYPE=home:%s\n", pst_rfc2426_escape(contact->home_address.str, &result, &resultlen));
    }
    if (contact->business_address.str) {
        mb_printf(mb, "ADR;TYPE=work:%s;", contact->business_po_box.str      ? pst_rfc2426_escape(contact->business_po_box.str, &result, &resultlen) : "");
        mb_puts(mb, ";");
        mb_printf(mb, "%s;",               contact->business_street.str      ? pst_rfc2426_escape(contact->business_street.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->business_city.str        ? pst_rfc2426_escape(contact->business_city.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->business_state.str       ? pst_rfc2426_escape(contact->business_state.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",               contact->business_postal_code.str ? pst_rfc2426_escape(contact->business_postal_code.str, &result, &resultlen) : "");
        mb_printf(mb, "%s\n",              contact->business_country.str     ? pst_rfc2426_escape(contact->business_country.str, &result, &resultlen) : "");
        mb_printf(mb, "LABEL;TYPE=work:%s\n", pst_rfc2426_escape(contact->business_address.str, &result, &resultlen));
    }
    if (contact->other_address.str) {
        mb_printf(mb, "ADR;TYPE=postal:%s;", contact->other_po_box.str      ? pst_rfc2426_escape(contact->other_po_box.str, &result, &resultlen) : "");
        mb_puts(mb, ";");
        mb_printf(mb, "%s;",                 contact->other_street.str      ? pst_rfc2426_escape(contact->other_street.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",                 contact->other_city.str        ? pst_rfc2426_escape(contact->other_city.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",                 contact->other_state.str       ? pst_rfc2426_escape(contact->other_state.str, &result, &resultlen) : "");
        mb_printf(mb, "%s;",                 contact->other_postal_code.str ? pst_rfc2426_escape(contact->other_postal_code.str, &result, &resultlen) : "");
        mb_printf(mb, "%s\n",                contact->other_country.str     ? pst_rfc2426_escape(contact->other_country.str, &result, &resultlen) : "");
        mb_printf(mb, "LABEL;TYPE=postal:%s\n", pst_rfc2426_escape(contact->other_address.str, &result, &resultlen));
    }

    if (contact->business_fax.str)    mb_printf(mb, "TEL;TYPE=work,fax:%s\n",   pst_rfc2426_escape(contact->business_fax.str, &result, &resultlen));
    if (contact->business_phone.str)  mb_printf(mb, "TEL;TYPE=work,voice:%s\n", pst_rfc2426_escape(contact->business_phone.str, &result, &resultlen));
    if (contact->business_phone2.str) mb_printf(mb, "TEL;TYPE=work,voice:%s\n", pst_rfc2426_escape(contact->business_phone2.str, &result, &resultlen));
    if (contact->car_phone.str)       mb_printf(mb, "TEL;TYPE=car,voice:%s\n",  pst_rfc2426_escape(contact->car_phone.str, &result, &resultlen));
    if (contact->home_fax.str)        mb_printf(mb, "TEL;TYPE=home,fax:%s\n",   pst_rfc2426_escape(contact->home_fax.str, &result, &resultlen));
    if (contact->home_phone.str)      mb_printf(mb, "TEL;TYPE=home,voice:%s\n", pst_rfc2426_escape(contact->home_phone.str, &result, &resultlen));
    if (contact->home_phone2.str)     mb_printf(mb, "TEL;TYPE=home,voice:%s\n", pst_rfc2426_escape(contact->home_phone2.str, &result, &resultlen));
    if (contact->isdn_phone.str)      mb_printf(mb, "TEL;TYPE=isdn:%s\n",       pst_rfc2426_escape(contact->isdn_phone.str, &result, &resultlen));
    if (contact->mobile_phone.str)    mb_printf(mb, "TEL;TYPE=cell,voice:%s\n", pst_rfc2426_escape(contact->mobile_phone.str, &result, &resultlen));
    if (contact->other_phone.str)     mb_printf(mb, "TEL;TYPE=msg:%s\n",        pst_rfc2426_escape(contact->other_phone.str, &result, &resultlen));
    if (contact->pager_phone.str)     mb_printf(mb, "TEL;TYPE=pager:%s\n",      pst_rfc2426_escape(contact->pager_phone.str, &result, &resultlen));
    if (contact->primary_fax.str)     mb_printf(mb, "TEL;TYPE=fax,pref:%s\n",   pst_rfc2426_escape(contact->primary_fax.str, &result, &resultlen));
    if (contact->primary_phone.str)   mb_printf(mb, "TEL;TYPE=phone,pref:%s\n", pst_rfc2426_escape(contact->primary_phone.str, &result, &resultlen));
    if (contact->radio_phone.str)     mb_printf(mb, "TEL;TYPE=pcs:%s\n",        pst_rfc2426_escape(contact->radio_phone.str, &result, &resultlen));
    if (contact->telex.str)           mb_printf(mb, "TEL;TYPE=bbs:%s\n",        pst_rfc2426_escape(contact->telex.str, &result, &resultlen));
    if (contact->job_title.str)       mb_printf(mb, "TITLE:%s\n",               pst_rfc2426_escape(contact->job_title.str, &result, &resultlen));
    if (contact->profession.str)      mb_printf(mb, "ROLE:%s\n",                pst_rfc2426_escape(contact->profession.str, &result, &resultlen));
    if (contact->assistant_name.str || contact->assistant_phone.str) {
        mb_puts(mb, "AGENT:BEGIN:VCARD\n");
        if (contact->assistant_name.str)  mb_printf(mb, "FN:%s\n",  pst_rfc2426_escape(contact->assistant_name.str, &result, &resultlen));
        if (contact->assistant_phone.str) mb_printf(mb, "TEL:%s\n", pst_rfc2426_escape(contact->assistant_phone.str, &result, &resultlen));
    }
    if (contact->company_name.str) mb_printf(mb, "ORG:%s\n",  pst_rfc2426_escape(contact->company_name.str, &result, &resultlen));
    if (item->comment.str)         mb_printf(mb, "NOTE:%s\n", pst_rfc2426_escape(item->comment.str, &result, &resultlen));
    if (item->body.str)            mb_printf(mb, "NOTE:%s\n", pst_rfc2426_escape(item->body.str, &result, &resultlen));

    write_extra_categories(mb, item);
    mb_puts(mb, "VERSION:3.0\nEND:VCARD\n\n");
    free(result);
}

static void write_journal(MemBuf *mb, pst_item *item) {
    char *result = NULL;
    size_t resultlen = 0;
    char time_buffer[32];
    pst_item_journal *journal = item->journal;

    pst_convert_utf8_null(item, &item->subject);
    pst_convert_utf8_null(item, &item->body);

    mb_puts(mb, "BEGIN:VJOURNAL\n");
    if (item->create_date)
        mb_printf(mb, "DTSTAMP:%s\n", pst_rfc2445_datetime_format(item->create_date, sizeof(time_buffer), time_buffer));
    else
        mb_printf(mb, "DTSTAMP:%s\n", pst_rfc2445_datetime_format_now(sizeof(time_buffer), time_buffer));
    if (item->create_date)
        mb_printf(mb, "CREATED:%s\n", pst_rfc2445_datetime_format(item->create_date, sizeof(time_buffer), time_buffer));
    if (item->modify_date)
        mb_printf(mb, "LAST-MOD:%s\n", pst_rfc2445_datetime_format(item->modify_date, sizeof(time_buffer), time_buffer));
    if (item->subject.str)
        mb_printf(mb, "SUMMARY:%s\n", pst_rfc2426_escape(item->subject.str, &result, &resultlen));
    if (item->body.str)
        mb_printf(mb, "DESCRIPTION:%s\n", pst_rfc2426_escape(item->body.str, &result, &resultlen));
    if (journal && journal->start)
        mb_printf(mb, "DTSTART;VALUE=DATE-TIME:%s\n", pst_rfc2445_datetime_format(journal->start, sizeof(time_buffer), time_buffer));
    mb_puts(mb, "END:VJOURNAL\n\n");
    free(result);
}

static int64_t extract_item_mtime(pst_item *item) {
    if (item->email) {
        if (item->email->sent_date)    return (int64_t)pst_fileTimeToUnixTime(item->email->sent_date);
        if (item->email->arrival_date) return (int64_t)pst_fileTimeToUnixTime(item->email->arrival_date);
    }
    if (item->modify_date) return (int64_t)pst_fileTimeToUnixTime(item->modify_date);
    if (item->create_date) return (int64_t)pst_fileTimeToUnixTime(item->create_date);
    return (int64_t)time(NULL);
}

int eml_render_item(MemBuf *mb,
                    pst_item *item,
                    pst_file *pst,
                    const EmlWriterOpts *opts,
                    const char **out_ext,
                    int64_t *out_mtime) {
    if (!item || !mb) return 0;
    mb_reset(mb);

    if (item->folder && item->file_as.str) {
        return 0;
    }

    if (item->email && (item->type == PST_TYPE_NOTE ||
                        item->type == PST_TYPE_SCHEDULE ||
                        item->type == PST_TYPE_REPORT)) {
        char *extra_mime_headers = NULL;
        write_normal_email(mb, item, pst, opts, 0, &extra_mime_headers);
        *out_ext = ".eml";
        *out_mtime = extract_item_mtime(item);
        return (!mb->oom && mb->len > 0) ? 1 : 0;
    }

    if (item->contact && item->type == PST_TYPE_CONTACT) {
        write_vcard(mb, item, item->contact);
        *out_ext = ".vcf";
        *out_mtime = extract_item_mtime(item);
        return (!mb->oom && mb->len > 0) ? 1 : 0;
    }

    if (item->journal && item->type == PST_TYPE_JOURNAL) {
        write_journal(mb, item);
        *out_ext = ".ics";
        *out_mtime = extract_item_mtime(item);
        return (!mb->oom && mb->len > 0) ? 1 : 0;
    }

    if (item->appointment && item->type == PST_TYPE_APPOINTMENT) {
        write_schedule_part_data(mb, item, NULL, NULL);
        mb_putc(mb, '\n');
        *out_ext = ".ics";
        *out_mtime = extract_item_mtime(item);
        return (!mb->oom && mb->len > 0) ? 1 : 0;
    }

    return 0;
}
