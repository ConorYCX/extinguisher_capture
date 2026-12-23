/* Optional device regression checks. Never changes a clock used for upload. */
#include <assert.h>

static void camera_clock_regression_checks(void)
{
    const char *invalid[] = {
        "", "OK", "+CCLK: \"00/01/01,00:00:00+00\"",
        "+CCLK: \"70/01/01,00:01:28+32\"",
        "+CCLK: \"26/00/01,12:00:00+32\"", "+CCLK: \"26/13/01,12:00:00+32\"",
        "+CCLK: \"26/02/29,12:00:00+32\"", "+CCLK: \"26/04/31,12:00:00+32\"",
        "+CCLK: \"26/12/00,12:00:00+32\"", "+CCLK: \"26/12/02,24:00:00+32\"",
        "+CCLK: \"26/12/02,12:60:00+32\"", "+CCLK: \"26/12/02,12:00:60+32\"",
        "+CCLK: \"26/12/02,12:00:00+99\"", "+CCLK: \"26/12/02,12:00:00-49\"",
        "+CCLK: \"26/12/02,12:00:00+\"", "+CCLK: \"26/12/02,12:00:00+32",
        "+CCLK: \"26/12/02,12:00:", "+CCLK: \"26/12/02,12:00:00junk\"",
    };
    time_t utc = 123;
    assert(!camera_modem_clock_parse(NULL, true, &utc));
    assert(!camera_modem_clock_parse("", true, NULL));
    assert(!camera_clock_valid(0));
    assert(!camera_clock_valid(1704067199));
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        utc = 123;
        assert(!camera_modem_clock_parse(invalid[i], true, &utc));
        assert(utc == 123);
    }
    assert(camera_modem_clock_parse("AT+CCLK?\r\n+CCLK: \"26/12/02,12:00:00+32\"\r\nOK\r\n", true, &utc));
    assert(utc == 1796212800);
    assert(camera_http_date_parse("HTTP/1.1 200 OK\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\nConnection: close\r\n\r\n", &utc));
    assert(utc == 1796266800);
    assert(camera_http_date_parse("+MIPSEND: 0,144\r\nOK\r\n+MIPURC: recv\r\nHTTP/1.1 400 Bad Request\r\ndate: Thu, 03 Dec 2026 03:00:00 GMT\r\nAge: 0\r\n\r\n", &utc));
    const char *invalid_http[] = {
        "HTTP/1.1 200 OK\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\n",
        "HTTP/1.1 200 OK\r\n\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\n",
        "HTTP/1.1 200 OK\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\nAge: 10\r\n\r\n",
        "HTTP/1.1 200 OK\r\nDate: Wed, 03 Dec 2026 03:00:00 GMT\r\n\r\n",
        "HTTP/1.1 200 OK\r\nDate: Thu, 03 Dec 2026 03:00:00 CST\r\n\r\n",
        "HTTP/1.1 500 Error\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\n\r\n",
        "HTTP/1.1 200 OK\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\nDate: Thu, 03 Dec 2026 03:00:00 GMT\r\n\r\n",
        "HTTP/1.1 200 OK\r\nDate: Thu, 31 Feb 2026 03:00:00 GMT\r\n\r\n",
    };
    for (unsigned i = 0; i < sizeof(invalid_http)/sizeof(invalid_http[0]); ++i) {
        utc = 123;
        assert(!camera_http_date_parse(invalid_http[i], &utc));
        assert(utc == 123);
    }
    ESP_LOGI(TAG, "HTTP_DATE_REGRESSION_PASS: GMT, split headers, status, cache age, duplicates and invalid dates");
    assert(camera_modem_clock_parse("+CCLK: \"26/12/02,12:00:00+32\"", false, &utc));
    assert(utc == 1796184000);
    assert(camera_modem_clock_parse("+CCLK: \"26/12/02,12:00:00-20\"", false, &utc));
    assert(utc == 1796230800);
    assert(camera_modem_clock_parse("+CCLK: \"2024/02/29,00:00:00+00\"", true, &utc));
    assert(utc == 1709164800);
    assert(camera_modem_clock_parse("+CCLK: \"26/12/02,12:00:00\"", true, &utc));
    assert(utc == 1796212800);
    ESP_LOGI(TAG, "CLOCK_REGRESSION_PASS: invalid/default/truncated dates, leap day and timezone handling");
}
