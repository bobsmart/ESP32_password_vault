#pragma once

// =============================================================================
//  Authenticated HTTP audio source
//
//  ESP8266Audio's AudioFileSourceHTTPStream cannot send HTTP Basic auth (the
//  .htpasswd case), and it does not support calling any subclass because the
//  HTTPClient member is private. This is a small drop-in AudioFileSource that
//  streams over HTTPClient with setAuthorization().
// =============================================================================

#include <Arduino.h>
#include <AudioFileSource.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <string.h>

class AudioFileSourceHttpAuth : public AudioFileSource {
public:
    AudioFileSourceHttpAuth(const char* url, const char* user, const char* pass) {
        setAuth(user, pass);
        open(url);
    }

    ~AudioFileSourceHttpAuth() override {
        close();
    }

    void setAuth(const char* user, const char* pass) {
        _user[0] = '\0';
        _pass[0] = '\0';
        if (user && user[0]) {
            strncpy(_user, user, sizeof(_user) - 1);
            strncpy(_pass, pass ? pass : "", sizeof(_pass) - 1);
        }
    }

    bool open(const char* url) override {
        if (!url) return false;

        strncpy(_url, url, sizeof(_url) - 1);
        _url[sizeof(_url) - 1] = '\0';

        _http.setConnectTimeout(8000);
        _http.setTimeout(8000);
        _http.setReuse(false);

        if (!_http.begin(_client, _url)) {
            Serial.printf("[AUDIO] HTTP begin failed: %s\n", _url);
            return false;
        }
        if (_user[0]) _http.setAuthorization(_user, _pass);

        int code = _http.GET();
        if (code != HTTP_CODE_OK) {
            Serial.printf("[AUDIO] HTTP %d for %s%s\n", code, _url,
                          (code == 401) ? "  (auth rejected - check .htpasswd user/pass)" : "");
            _http.end();
            return false;
        }

        _size = _http.getSize();
        _pos = 0;
        _is_open = true;
        Serial.printf("[AUDIO] streaming %s (%d bytes)\n", _url, _size);
        return true;
    }

    uint32_t read(void* data, uint32_t len) override {
        return readInternal(data, len, false);
    }

    uint32_t readNonBlock(void* data, uint32_t len) override {
        return readInternal(data, len, true);
    }

    bool seek(int32_t pos, int dir) override {
        // Only forward-restart is needed by the MP3 decoder on stream errors
        if (!_is_open) return false;
        char range[24];
        snprintf(range, sizeof(range), "bytes=%ld-", (long)pos);
        _http.end();
        if (!_http.begin(_client, _url)) return false;
        if (_user[0]) _http.setAuthorization(_user, _pass);
        _http.addHeader("Range", range);
        if (_http.GET() != HTTP_CODE_OK && _http.getSize() < 0) {
            _http.end();
            return false;
        }
        _pos = (uint32_t)pos;
        return true;
    }

    bool close() override {
        if (_is_open) {
            _http.end();
            _is_open = false;
        }
        return true;
    }

    bool isOpen() override {
        return _is_open && _http.connected();
    }

    uint32_t getSize() override {
        return (_size > 0) ? (uint32_t)_size : 0;
    }

    uint32_t getPos() override {
        return _pos;
    }

private:
    uint32_t readInternal(void* data, uint32_t len, bool nonBlock) {
        if (!_is_open || !data || len == 0) return 0;

        NetworkClient* st = _http.getStreamPtr();
        if (!st || !_http.connected()) return 0;

        if (nonBlock) {
            int avail = st->available();
            if (avail <= 0) return 0;
            if ((uint32_t)avail < len) len = (uint32_t)avail;
        } else {
            uint32_t t0 = millis();
            while (st->available() == 0) {
                if (!_http.connected()) return 0;
                if (millis() - t0 > 3000) {
                    Serial.println("[AUDIO] read stalled 3 s, giving up");
                    return 0;
                }
                delay(5);
            }
            // never wait for 'len' bytes: return what has arrived
            int avail = st->available();
            if (avail > 0 && (uint32_t)avail < len) len = (uint32_t)avail;
        }

        int got = st->read((uint8_t*)data, len);   // non-blocking, returns >= 1
        if (got > 0) _pos += (uint32_t)got;
        return (got > 0) ? (uint32_t)got : 0;
    }

    NetworkClient _client;
    HTTPClient    _http;
    char          _url[192]  = {0};
    char          _user[33]  = {0};
    char          _pass[65]  = {0};
    uint32_t      _pos = 0;
    int           _size = -1;
    bool          _is_open = false;
};
