#include "remote_dir.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <string.h>
#include <strings.h>

#define RD_MAX_BODY (48 * 1024)

// =============================================================================
// Helpers
// =============================================================================

static const char* ext_of(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot ? dot : "";
}

// Collect the body into a heap buffer. Avoids Arduino String entirely: no
// per-entry substring allocations, no c_str() truncation, and it decodes chunked
// transfer encoding via HTTPClient::writeToStream().
class RdSink : public Stream {
public:
    explicit RdSink(size_t limit) : _limit(limit) {}
    ~RdSink() { free(_buf); }

    size_t write(uint8_t b) override { return write(&b, 1); }

    size_t write(const uint8_t* data, size_t n) override {
        if (_len + n > _limit) n = _limit - _len;
        if (n == 0) return 0;
        if (_len + n > _cap) {
            size_t nc = _cap ? _cap * 2 : 8192;
            if (nc > _limit) nc = _limit;
            uint8_t* nb = (uint8_t*)realloc(_buf, nc);
            if (!nb) return 0;
            _buf = nb;
            _cap = nc;
        }
        memcpy(_buf + _len, data, n);
        _len += n;
        return n;
    }

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    const char* data() const { return _buf ? (const char*)_buf : ""; }
    size_t length() const { return _len; }

private:
    uint8_t* _buf   = nullptr;
    size_t   _len   = 0;
    size_t   _cap   = 0;
    size_t   _limit = 0;
};

int rd_list(const char* url, const char* user, const char* pass,
            rd_entry_t* out, int max_entries) {
    if (!url || !out || max_entries <= 0) return 0;

    // Static: HTTPClient + NetworkClient are large and this runs from worker
    // tasks with a few KB of stack.
    static HTTPClient http;
    static NetworkClient client;

    http.setConnectTimeout(6000);
    http.setTimeout(8000);
    http.setReuse(false);

    if (!http.begin(client, url)) {
        Serial.printf("[HTTP] begin failed: %s\n", url);
        return -1;
    }

    if (user && user[0]) http.setAuthorization(user, pass ? pass : "");

    int code = http.GET();
    if (code != 200) {
        Serial.printf("[HTTP] GET %s -> %d%s\n", url, code,
                      (code < 0) ? "  (no connection: wrong server IP, or server down)" : "");
        http.end();
        return (code < 0) ? -1 : -code;
    }

    RdSink sink(RD_MAX_BODY);
    int written = http.writeToStream(&sink);   // decodes chunked framing
    int size = http.getSize();
    http.end();

    if (written < 0 || sink.length() == 0) {
        Serial.printf("[HTTP] empty listing from %s (%d)\n", url, size);
        return -1;
    }

    Serial.printf("[HTTP] listing %s (%u bytes%s)\n", url, (unsigned)sink.length(),
                  (size < 0) ? ", chunked" : "");

    int count = rd_parse_html(sink.data(), sink.length(), url, out, max_entries);

    Serial.printf("[HTTP] %d entries (stack free %u)\n", count,
                  (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
    return count;
}
