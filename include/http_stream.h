#pragma once

// =============================================================================
//  HttpStream — an Arduino Stream over an HTTP GET response.
//
//  Exists because the media server sends chunked bodies (no Content-Length),
//  which must be de-framed before the bytes reach a decoder, and because
//  LovyanGFX can decode JPEG/PNG straight from a Stream: that removes the need
//  to hold a whole photo in RAM on a board with no PSRAM.
//
//  Also keeps the first N bytes in a replay buffer, so the caller can sniff the
//  image header (for dimensions) and then rewind to decode from the start.
// =============================================================================

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <string.h>
#include <stdlib.h>

class HttpStream : public Stream {
public:
    ~HttpStream() { end(); }

    bool begin(const char* url, const char* user, const char* pass,
               uint32_t connect_ms = 6000, uint32_t read_ms = 8000) {
        end();
        if (!url) return false;

        _http.setConnectTimeout(connect_ms);
        _http.setTimeout(read_ms);
        _http.setReuse(false);

        if (!_http.begin(_client, url)) {
            Serial.printf("[IMG] begin failed: %s\n", url);
            return false;
        }
        if (user && user[0]) _http.setAuthorization(user, pass ? pass : "");

        int code = _http.GET();
        if (code != HTTP_CODE_OK) {
            Serial.printf("[IMG] HTTP %d %s%s\n", code, url,
                          (code == 401) ? " (auth rejected)" : "");
            _http.end();
            return false;
        }

        _content_len = _http.getSize();       // -1 => chunked
        _chunked     = (_content_len < 0);
        _chunk_left  = 0;
        _eof         = false;
        _opened      = true;
        _pre_len     = 0;
        _pre_pos     = 0;

        return true;
    }

    void end() {
        if (_opened) {
            _http.end();
            _opened = false;
        }
        _pre_len = 0;
        _pre_pos = 0;
    }

    bool isChunked() const { return _chunked; }
    int  contentLength() const { return _content_len; }

    // ---- Stream interface ----
    int available() override {
        if (!_opened) return 0;
        if (_pre_pos < _pre_len) return 1;
        NetworkClient* st = _http.getStreamPtr();
        if (!st) return 0;
        if (_chunked && _chunk_left == 0) {
            // a new chunk header is pending: only claim data once it is parsed
            return st->available() ? 1 : 0;
        }
        return st->available();
    }

    int read() override {
        uint8_t b;
        return (readBytes((char*)&b, 1) == 1) ? (int)b : -1;
    }

    int peek() override {
        if (_pre_pos < _pre_len) return (uint8_t)_pre[_pre_pos];
        NetworkClient* st = _http.getStreamPtr();
        return st ? st->peek() : -1;
    }

    // read-only stream
    size_t write(uint8_t) override { return 0; }
    size_t write(const uint8_t*, size_t) override { return 0; }
    void flush() override {}

    size_t readBytes(char* buffer, size_t length) override {
        if (!_opened || !buffer || length == 0) return 0;

        size_t total = 0;
        uint32_t stall_start = millis();

        while (total < length && !_eof) {
            // replay the sniffed prologue first
            if (_pre_pos < _pre_len) {
                size_t n = _pre_len - _pre_pos;
                if (n > length - total) n = length - total;
                memcpy(buffer + total, _pre + _pre_pos, n);
                _pre_pos += n;
                total += n;
                continue;
            }

            NetworkClient* st = _http.getStreamPtr();
            if (!st) break;

            if (_chunked) {
                if (_chunk_left == 0 && !nextChunk()) break;
            }

            if (st->available() <= 0) {
                if (!_http.connected()) { _eof = true; break; }
                if (millis() - stall_start > 5000) {
                    Serial.println("[IMG] stream stalled");
                    break;
                }
                delay(1);            // yields: keeps the idle task (WDT) alive
                continue;
            }
            stall_start = millis();

            size_t want = length - total;
            if (_chunked && _chunk_left < want) want = _chunk_left;

            int got = st->read((uint8_t*)buffer + total, want);
            if (got <= 0) break;

            total += (size_t)got;
            if (_chunked) _chunk_left -= (uint32_t)got;

            // sniffed prologue: keep a copy so rewind() can replay it
            if (_pre_len < sizeof(_pre)) {
                size_t room = sizeof(_pre) - _pre_len;
                if (room > (size_t)got) room = (size_t)got;
                memcpy(_pre + _pre_len, buffer + total - room, room);
                _pre_len += room;
            }
        }
        return total;
    }

    // Replay everything read so far (up to the prologue buffer) once more
    void rewind() { _pre_pos = 0; }

private:
    bool nextChunk() {
        NetworkClient* st = _http.getStreamPtr();
        if (!st) return false;

        char line[16];
        int li = 0;
        uint32_t t0 = millis();

        while (li < (int)sizeof(line) - 1) {
            while (st->available() == 0) {
                if (!_http.connected()) { _eof = true; return false; }
                if (millis() - t0 > 5000) { _eof = true; return false; }
                delay(1);
            }
            int c = st->read();
            if (c < 0) break;
            if (c == '\r') continue;
            if (c == '\n') break;
            line[li++] = (char)c;
            t0 = millis();
        }
        line[li] = '\0';
        if (li == 0) return false;

        _chunk_left = (uint32_t)strtoul(line, nullptr, 16);
        if (_chunk_left == 0) {
            _eof = true;
            return false;
        }
        return true;
    }

    HTTPClient    _http;
    NetworkClient _client;

    int      _content_len = -1;
    bool     _chunked     = false;
    uint32_t _chunk_left  = 0;
    bool     _eof         = false;
    bool     _opened      = false;

    uint8_t  _pre[4096];
    size_t   _pre_len = 0;
    size_t   _pre_pos = 0;
};

// ---------------------------------------------------------------------------
//  Read the pixel dimensions out of a JPEG header (SOF0/SOF1/SOF2).
//  Consumes bytes from the stream; call stream.rewind() afterwards.
// ---------------------------------------------------------------------------
inline bool jpeg_read_size(Stream& s, uint32_t* width, uint32_t* height) {
    if (!width || !height) return false;

    int b0 = s.read();
    int b1 = s.read();
    if (b0 != 0xFF || b1 != 0xD8) return false;          // not SOI

    for (int guard = 0; guard < 64; guard++) {
        int m = s.read();
        if (m < 0) return false;
        if (m != 0xFF) continue;                         // resync

        int marker = s.read();
        while (marker == 0xFF) marker = s.read();        // fill bytes
        if (marker < 0) return false;

        // standalone markers carry no payload
        if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) continue;

        int hi = s.read();
        int lo = s.read();
        if (hi < 0 || lo < 0) return false;
        uint32_t seglen = ((uint32_t)hi << 8) | (uint32_t)lo;
        if (seglen < 2) return false;

        // SOF0..SOF3, SOF5..SOF7, SOF9..SOF11, SOF13..SOF15
        if ((marker >= 0xC0 && marker <= 0xCF) &&
            marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            int precision = s.read();
            int hh = s.read();
            int hl = s.read();
            int wh = s.read();
            int wl = s.read();
            if (precision < 0 || hh < 0 || hl < 0 || wh < 0 || wl < 0) return false;
            *height = ((uint32_t)hh << 8) | (uint32_t)hl;
            *width  = ((uint32_t)wh << 8) | (uint32_t)wl;
            return (*width > 0 && *height > 0);
        }

        // skip this segment
        for (uint32_t i = 2; i < seglen; i++) {
            if (s.read() < 0) return false;
        }
    }
    return false;
}
