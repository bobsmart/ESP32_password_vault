// ESP32-audioI2S 4.0.1 declares Decoder::getStreamTitle()/whoIsIt() but the
// base implementations are missing from the release, leaving the abstract
// Decoder vtable undefined at link time. Provide them here instead of patching
// the dependency (keeps .pio/libdeps disposable).
#include <Audio.h>

const char* Decoder::getStreamTitle() {
    return "";
}

const char* Decoder::whoIsIt() {
    return "decoder";
}
