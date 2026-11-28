#include <Arduino.h>
#include <AsyncTCP.h>
#include <DNSServer.h>
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <string.h>

#include "web_bundle.h"

// ============================================================================
// OUT ON PAROLE (shaydex-codes/outonparole WASM Port) // ESP32-S3 Host + MP Hub
// Serves the real WebAssembly + WebGL2 + OGG C port & syncs players/world over /ws
// ============================================================================
static const char* AP_SSID = "OUTONPAROLE-S3";
static const char* MDNS_HOST = "parole";
static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_GW(192, 168, 4, 1);
static const IPAddress AP_MASK(255, 255, 255, 0);

static constexpr size_t MAX_SLOTS = 8;
static constexpr size_t RX_Q_CAP = 64;
static constexpr size_t RX_MAX_LEN = 320;

struct Slot {
    bool active;
    uint32_t clientId;
};

struct RxFrame {
    uint32_t clientId;
    uint16_t len;
    char data[RX_MAX_LEN];
};

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static DNSServer dnsServer;

static Slot slots[MAX_SLOTS];
static portMUX_TYPE qMux = portMUX_INITIALIZER_UNLOCKED;
static RxFrame rxQ[RX_Q_CAP];
static volatile size_t qHead = 0, qTail = 0;

static float syncedClockSec = 0.0f;
static float syncedDayHours = 17.5f;
static uint32_t lastClkMs = 0;

static int findSlot(uint32_t cid) {
    for (int i = 0; i < (int)MAX_SLOTS; i++) {
        if (slots[i].active && slots[i].clientId == cid) return i;
    }
    return -1;
}

static int lowestActiveSlot() {
    for (int i = 0; i < (int)MAX_SLOTS; i++) {
        if (slots[i].active) return i;
    }
    return -1;
}

static void broadcastExcept(uint32_t skipCid, const char* msg, size_t len) {
    for (int i = 0; i < (int)MAX_SLOTS; i++) {
        if (slots[i].active && slots[i].clientId != skipCid) {
            ws.text(slots[i].clientId, msg, len);
        }
    }
}

static void onWsEvent(AsyncWebSocket* s, AsyncWebSocketClient* client, AwsEventType type,
                      void* arg, uint8_t* data, size_t len) {
    if (type == WS_EVT_CONNECT) {
        int slot = -1;
        for (int i = 0; i < (int)MAX_SLOTS; i++) {
            if (!slots[i].active) {
                slots[i].active = true;
                slots[i].clientId = client->id();
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            client->close();
            return;
        }
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"t\":\"you\",\"id\":%d}", slot);
        client->text(buf);
        snprintf(buf, sizeof(buf), "{\"t\":\"clk\",\"c\":%.2f,\"h\":%.3f}", syncedClockSec, syncedDayHours);
        client->text(buf);
        Serial.printf("[WS] Player slot %d joined (cid=%u)\n", slot, (unsigned)client->id());
    } else if (type == WS_EVT_DISCONNECT) {
        int slot = findSlot(client->id());
        if (slot >= 0) {
            slots[slot].active = false;
            char buf[64];
            int n = snprintf(buf, sizeof(buf), "{\"t\":\"bye\",\"id\":%d}", slot);
            broadcastExcept(client->id(), buf, (size_t)n);
            Serial.printf("[WS] Player slot %d left\n", slot);
        }
    } else if (type == WS_EVT_DATA) {
        AwsFrameInfo* info = (AwsFrameInfo*)arg;
        if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT && len > 2) {
            portENTER_CRITICAL(&qMux);
            size_t next = (qHead + 1) % RX_Q_CAP;
            if (next != qTail) {
                rxQ[qHead].clientId = client->id();
                size_t copyLen = len < RX_MAX_LEN - 1 ? len : RX_MAX_LEN - 1;
                memcpy(rxQ[qHead].data, data, copyLen);
                rxQ[qHead].data[copyLen] = '\0';
                rxQ[qHead].len = (uint16_t)copyLen;
                qHead = next;
            }
            portEXIT_CRITICAL(&qMux);
        }
    }
}

static void relayFrame(const RxFrame& f) {
    int slot = findSlot(f.clientId);
    if (slot < 0) return;

    // World clock sync from lowest active slot (timekeeper)
    if (strstr(f.data, "\"t\":\"clk\"")) {
        if (slot == lowestActiveSlot()) {
            const char* cp = strstr(f.data, "\"c\":");
            const char* hp = strstr(f.data, "\"h\":");
            if (cp) syncedClockSec = strtof(cp + 4, nullptr);
            if (hp) syncedDayHours = strtof(hp + 4, nullptr);
            broadcastExcept(f.clientId, f.data, f.len);
        }
        return;
    }

    // Inject authoritative sender slot `"id":N,` right after opening `{` and relay to all peers
    if (f.data[0] != '{') return;
    static char out[RX_MAX_LEN + 24];
    int n = snprintf(out, sizeof(out), "{\"id\":%d,%s", slot, f.data + 1);
    if (n > 0 && (size_t)n < sizeof(out)) {
        broadcastExcept(f.clientId, out, (size_t)n);
    }
}

void setup() {
    Serial.begin(115200);
    delay(150);
    memset(slots, 0, sizeof(slots));
    Serial.println("\n[OUTONPAROLE-S3] Booting shaydex-codes/outonparole WASM + MP Host...");

    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
    WiFi.softAP(AP_SSID, nullptr, 6, 0, 8);
    dnsServer.start(53, "*", AP_IP);
    MDNS.begin(MDNS_HOST);

    ws.onEvent(onWsEvent);
    server.addHandler(&ws);

    auto serveIndex = [](AsyncWebServerRequest* req) {
        AsyncWebServerResponse* res = req->beginResponse_P(200, "text/html; charset=utf-8", INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
        res->addHeader("Content-Encoding", "gzip");
        res->addHeader("Cache-Control", "no-cache");
        req->send(res);
    };
    server.on("/", HTTP_GET, serveIndex);
    server.on("/index.html", HTTP_GET, serveIndex);

    server.on("/outonparole.js", HTTP_GET, [](AsyncWebServerRequest* req) {
        AsyncWebServerResponse* res = req->beginResponse_P(200, "application/javascript; charset=utf-8", GAME_JS_GZ, GAME_JS_GZ_LEN);
        res->addHeader("Content-Encoding", "gzip");
        res->addHeader("Cache-Control", "public, max-age=3600");
        req->send(res);
    });

    server.on("/outonparole.wasm", HTTP_GET, [](AsyncWebServerRequest* req) {
        AsyncWebServerResponse* res = req->beginResponse_P(200, "application/wasm", GAME_WASM_GZ, GAME_WASM_GZ_LEN);
        res->addHeader("Content-Encoding", "gzip");
        res->addHeader("Cache-Control", "public, max-age=3600");
        req->send(res);
    });

    server.onNotFound(serveIndex);
    server.begin();

    Serial.printf("[OUTONPAROLE-S3] SoftAP '%s' @ http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
    Serial.printf("[OUTONPAROLE-S3] WASM port payload: html=%u B, js=%u B, wasm=%u B (gzip)\n",
                  (unsigned)INDEX_HTML_GZ_LEN, (unsigned)GAME_JS_GZ_LEN, (unsigned)GAME_WASM_GZ_LEN);
    lastClkMs = millis();
}

void loop() {
    dnsServer.processNextRequest();
    ws.cleanupClients();

    while (true) {
        RxFrame item;
        bool has = false;
        portENTER_CRITICAL(&qMux);
        if (qTail != qHead) {
            item = rxQ[qTail];
            qTail = (qTail + 1) % RX_Q_CAP;
            has = true;
        }
        portEXIT_CRITICAL(&qMux);
        if (!has) break;
        relayFrame(item);
    }

    uint32_t now = millis();
    if (now - lastClkMs >= 1000) {
        float dt = (now - lastClkMs) * 0.001f;
        lastClkMs = now;
        if (lowestActiveSlot() < 0) {
            syncedClockSec += dt;
            syncedDayHours = fmodf(syncedDayHours + dt / 60.0f, 24.0f);
        }
    }
}
