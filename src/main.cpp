#include <Arduino.h>
#include <AsyncTCP.h>
#include <DNSServer.h>
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <math.h>

#include "webpage.h"

// ============================================================================
// OUT ON PAROLE // ESP32-S3 Multiplayer Open-World Server
// Adapted from shaydex-codes/outonparole for ESP32-S3 SoftAP + WebSocket Sync
// ============================================================================
static const char* AP_SSID = "OUTONPAROLE-S3";
static const char* MDNS_HOST = "parole";
static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_GW(192, 168, 4, 1);
static const IPAddress AP_MASK(255, 255, 255, 0);

static constexpr size_t MAX_PLAYERS = 6;
static constexpr size_t MAX_CARS = 18;
static constexpr size_t MAX_COPS = 8;
static constexpr size_t MAX_SHOPS = 4;
static constexpr size_t MAX_PICKUPS = 14;
static constexpr size_t MSG_Q_CAP = 64;
static constexpr size_t MSG_MAX_LEN = 256;
static constexpr size_t JSON_CAP = 24576;

static constexpr float WORLD_LIMIT = 205.0f;
static constexpr float WATER_Z = 206.0f;

// Shared Landmarks (must match web/index.html exactly)
static constexpr float WALT_X = -120.0f, WALT_Z = -30.0f;
static constexpr float PAWN_X = 88.0f, PAWN_Z = 26.0f;
static constexpr float SPRAY_X = 60.0f, SPRAY_Z = -120.0f;
static constexpr float EXPORT_X = -60.0f, EXPORT_Z = 194.0f;
static constexpr float HOSP_X = -150.0f, HOSP_Z = -150.0f;
static constexpr float PREC_X = 120.0f, PREC_Z = -150.0f;

enum CarModel : uint8_t {
    CAR_SEDAN = 0,
    CAR_COMPACT = 1,
    CAR_HATCH = 2,
    CAR_MINIVAN = 3,
    CAR_PICKUP = 4,
    CAR_SUV = 5,
    CAR_WAGON = 6,
    CAR_OFFROAD = 7,
    CAR_COP = 8,
    CAR_TAXI = 9,
};

enum CarAi : uint8_t {
    AI_PARKED = 0,
    AI_TRAFFIC = 1,
    AI_COP = 2,
    AI_FLEE = 3,
    AI_MISSION = 4,
    AI_WRECK = 5,
};

enum WeaponId : uint8_t {
    W_FIST = 0,
    W_PISTOL = 1,
    W_SMG = 2,
    W_SHOTGUN = 3,
};

struct WeaponDef {
    const char* name;
    float dmg;
    float range;
    uint16_t clipMax;
    uint16_t fireMs;
};

static const WeaponDef WEAPONS[4] = {
    {"Fists", 18.0f, 3.0f, 0, 380},
    {"Pistol", 28.0f, 85.0f, 12, 260},
    {"SMG", 16.0f, 72.0f, 30, 95},
    {"Shotgun", 56.0f, 38.0f, 6, 780},
};

struct Player {
    bool active;
    uint32_t clientId;
    char name[15];
    uint8_t colorIdx;
    float x, y, z;
    float yaw, pitch;
    uint8_t stance;      // 0=stand, 1=crouch
    int8_t carIdx;       // -1 on foot, 0..MAX_CARS-1
    float hp;
    float armor;
    int32_t cash;
    uint8_t weap;
    uint8_t ownedMask;   // bitmask for W_*
    uint16_t clip[4];
    uint16_t reserve[4];
    uint8_t heat;        // 0..5 wanted stars
    float heatScore;
    uint32_t lastCrimeMs;
    uint32_t lastShotMs;
    uint16_t kills;
    bool alive;
    uint8_t downKind;    // 0=none, 1=WASTED, 2=BUSTED
    uint32_t respawnAtMs;
    float arrestProg;
};

struct Car {
    bool active;
    uint8_t model;
    uint8_t colorIdx;
    float x, z;
    float yaw;
    float speed;
    float steer;
    float hp;
    int8_t driver;       // -1 none, 0..MAX_PLAYERS-1 human, 100+ AI
    uint8_t aiMode;
    bool siren;
    uint32_t hornUntilMs;
    uint32_t wreckUntilMs;
    // Grid lane navigation for AI traffic/cop/flee
    uint8_t laneAxis;    // 0=moving along X, 1=moving along Z
    int8_t laneDir;      // +1 or -1
    float laneCoord;     // fixed Z (if axis==0) or fixed X (if axis==1)
    uint32_t nextTurnMs;
};

struct Cop {
    bool active;
    bool swat;
    float x, z;
    float yaw;
    float hp;
    int8_t targetPlayer;
    uint32_t nextFireMs;
    uint32_t respawnAtMs;
};

struct Heli {
    bool active;
    float x, y, z;
    float yaw;
    float spotX, spotZ;
};

struct Shop {
    const char* name;
    float x, z;
    int32_t payout;
    uint32_t robbedUntilMs;
};

struct Pickup {
    bool active;
    uint8_t kind;  // 0=cash, 1=med, 2=ammo, 3=armor, 4=smg, 5=shotgun
    float x, z;
    int16_t value;
    uint32_t respawnAtMs;
};

struct RxMsg {
    uint32_t clientId;
    char data[MSG_MAX_LEN];
};

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static DNSServer dnsServer;

static Player players[MAX_PLAYERS];
static Car cars[MAX_CARS];
static Cop cops[MAX_COPS];
static Heli heli;
static Shop shops[MAX_SHOPS] = {
    {"Market Laundromat", -90.0f, 56.0f, 360, 0},
    {"Corner Deli", -32.0f, 88.0f, 260, 0},
    {"Harbor Liquor", 90.0f, 146.0f, 320, 0},
    {"Sunset Mart", 148.0f, -32.0f, 290, 0},
};
static Pickup pickups[MAX_PICKUPS];

// Shared Co-Op Mission State (Walt's 5 Out on Parole jobs)
static const char* MISSION_TITLES[5] = {
    "DAY THREE",
    "DALE'S WAGON",
    "SPIN CYCLE",
    "EXPORT QUALITY",
    "RAY RUNS",
};
static const int32_t MISSION_PAY[5] = {300, 450, 600, 800, 1200};
static uint8_t missionIdx = 0;
static uint8_t missionStep = 0; // 0=waiting at Walt's, 1=active, 2=lose cops
static int8_t missionCar = -1;
static uint32_t missionStartedMs = 0;
static float rayPinSec = 0.0f;

// Shared City World State
static float worldTimeHr = 16.5f; // Golden late-afternoon start -> sunset -> neon night
static uint8_t lightPhase = 0;    // 0=NS Green, 1=NS Yellow, 2=EW Green, 3=EW Yellow
static uint32_t lightTimerMs = 0;

// Thread-safe RX Queue from AsyncTCP -> main loop
static portMUX_TYPE qMux = portMUX_INITIALIZER_UNLOCKED;
static RxMsg rxQ[MSG_Q_CAP];
static volatile size_t qHead = 0, qTail = 0;

static char* jsonBuf = nullptr;
static char* eventBuf = nullptr;
static uint32_t lastTickMs = 0;
static uint32_t lastSnapMs = 0;

// ============================================================================
// Helpers
// ============================================================================
static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float dist2D(float ax, float az, float bx, float bz) {
    float dx = ax - bx, dz = az - bz;
    return sqrtf(dx * dx + dz * dz);
}

static float wrapAngle(float a) {
    while (a > PI) a -= 2.0f * PI;
    while (a < -PI) a += 2.0f * PI;
    return a;
}

static float snapRoad(float v) {
    float r = roundf(v / 60.0f) * 60.0f;
    return clampf(r, -180.0f, 180.0f);
}

// Building block collision: roads are centered at multiples of 60m with half-width 10m (7m road + 3m sidewalk)
// So buildings occupy inner 40x40 blocks where |x - nearestRoad| > 10.5 && |z - nearestRoad| > 10.5
static bool insideBuilding(float x, float z, float pad) {
    if (z > 186.0f) return false; // Harbor waterfront open
    float rx = fabsf(x - roundf(x / 60.0f) * 60.0f);
    float rz = fabsf(z - roundf(z / 60.0f) * 60.0f);
    // Keep Walt's lot & Respray courtyard partially open
    if (dist2D(x, z, WALT_X, WALT_Z) < 16.0f) return false;
    if (dist2D(x, z, SPRAY_X, SPRAY_Z) < 15.0f) return false;
    if (dist2D(x, z, PAWN_X, PAWN_Z) < 12.0f) return false;
    return (rx > (10.8f - pad)) && (rz > (10.8f - pad)) && (fabsf(x) < 208.0f) && (z > -208.0f && z < 185.0f);
}

static void pushOutOfBuildings(float& x, float& z, float pad) {
    x = clampf(x, -WORLD_LIMIT, WORLD_LIMIT);
    z = clampf(z, -WORLD_LIMIT, WATER_Z - 1.5f);
    if (!insideBuilding(x, z, pad)) return;
    float cx = roundf(x / 60.0f) * 60.0f;
    float cz = roundf(z / 60.0f) * 60.0f;
    float dx = x - cx;
    float dz = z - cz;
    float limit = 10.7f - pad;
    if (fabsf(dx) < fabsf(dz)) {
        x = cx + (dx >= 0 ? limit : -limit);
    } else {
        z = cz + (dz >= 0 ? limit : -limit);
    }
}

static bool extractStr(const char* src, const char* key, char* out, size_t outSz) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char* p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outSz) {
        char c = *p++;
        if (c == '\\' || c == '<' || c == '>') continue;
        out[i++] = c;
    }
    out[i] = '\0';
    return true;
}

static bool extractFloat(const char* src, const char* key, float& out) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char* p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    out = strtof(p, nullptr);
    return true;
}

static bool extractInt(const char* src, const char* key, int& out) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char* p = strstr(src, pat);
    if (!p) return false;
    p += strlen(pat);
    out = (int)strtol(p, nullptr, 10);
    return true;
}

static void broadcastEvent(const char* json) {
    ws.textAll(json);
}

static void broadcastNotice(const char* msg, const char* big = "") {
    if (!eventBuf) return;
    snprintf(eventBuf, 512, "{\"t\":\"msg\",\"m\":\"%s\",\"b\":\"%s\"}", msg, big);
    broadcastEvent(eventBuf);
}

static int findPlayerByClient(uint32_t cid) {
    for (int i = 0; i < (int)MAX_PLAYERS; i++) {
        if (players[i].active && players[i].clientId == cid) return i;
    }
    return -1;
}

static void addHeat(Player& p, float pts, uint32_t now) {
    p.heatScore = clampf(p.heatScore + pts, 0.0f, 160.0f);
    p.lastCrimeMs = now;
    uint8_t stars = 0;
    if (p.heatScore >= 120.0f) stars = 5;
    else if (p.heatScore >= 85.0f) stars = 4;
    else if (p.heatScore >= 52.0f) stars = 3;
    else if (p.heatScore >= 24.0f) stars = 2;
    else if (p.heatScore >= 8.0f) stars = 1;
    if (stars > p.heat) p.heat = stars;
}

// ============================================================================
// World & Entities Setup
// ============================================================================
static void spawnTrafficCar(int idx, uint8_t model, uint8_t colorIdx, uint8_t aiMode,
                            float x, float z, uint8_t axis, int8_t dir) {
    Car& c = cars[idx];
    c.active = true;
    c.model = model;
    c.colorIdx = colorIdx;
    c.x = x;
    c.z = z;
    c.laneAxis = axis;
    c.laneDir = dir;
    c.laneCoord = (axis == 0) ? snapRoad(z) : snapRoad(x);
    c.yaw = (axis == 0) ? (dir > 0 ? PI * 0.5f : -PI * 0.5f) : (dir > 0 ? 0.0f : PI);
    c.speed = (aiMode == AI_PARKED) ? 0.0f : 9.5f;
    c.steer = 0.0f;
    c.hp = 1000.0f;
    c.driver = (aiMode == AI_PARKED) ? -1 : 100;
    c.aiMode = aiMode;
    c.siren = (model == CAR_COP && aiMode == AI_COP);
    c.hornUntilMs = 0;
    c.wreckUntilMs = 0;
    c.nextTurnMs = millis() + 4000 + (idx * 713) % 5000;
}

static void initWorld() {
    memset(players, 0, sizeof(players));
    memset(cars, 0, sizeof(cars));
    memset(cops, 0, sizeof(cops));
    memset(&heli, 0, sizeof(heli));

    // Seed 18 diverse city vehicles (traffic, parked sports/pickups, taxis, cop cruisers)
    const struct { uint8_t m; uint8_t col; uint8_t ai; float x, z; uint8_t ax; int8_t dir; } initCars[MAX_CARS] = {
        {CAR_SEDAN,   0, AI_TRAFFIC, -120.0f,  -56.5f, 0,  1},
        {CAR_TAXI,    1, AI_TRAFFIC,   60.0f,    3.5f, 0,  1},
        {CAR_COMPACT, 2, AI_TRAFFIC,   -3.5f, -120.0f, 1,  1},
        {CAR_SUV,     3, AI_TRAFFIC,  120.0f,   56.5f, 0, -1},
        {CAR_PICKUP,  4, AI_TRAFFIC, -180.0f,  116.5f, 0,  1},
        {CAR_MINIVAN, 5, AI_TRAFFIC,   63.5f,  -60.0f, 1, -1},
        {CAR_HATCH,   6, AI_TRAFFIC,  -63.5f,   60.0f, 1,  1},
        {CAR_WAGON,   7, AI_TRAFFIC,  123.5f,  120.0f, 1, -1},
        {CAR_OFFROAD, 8, AI_TRAFFIC,    3.5f,  120.0f, 1, -1},
        {CAR_TAXI,    1, AI_TRAFFIC,  -60.0f,  -63.5f, 0, -1},
        {CAR_SEDAN,   9, AI_PARKED,  -112.0f,  -22.0f, 1,  1}, // Parked near Walt's
        {CAR_OFFROAD, 2, AI_PARKED,    80.0f,   20.0f, 0,  1}, // Parked near Pawn Kings
        {CAR_COMPACT, 4, AI_PARKED,   -52.0f,  180.0f, 0,  1}, // Parked at Harbor
        {CAR_SUV,     0, AI_PARKED,   135.0f,  -15.0f, 1, -1}, // Parked Sunset Terrace
        {CAR_COP,    10, AI_COP,      120.0f, -142.0f, 0, -1}, // Precinct patrol 1
        {CAR_COP,    10, AI_COP,      -60.0f,  -60.0f, 0,  1}, // Downtown patrol 2
        {CAR_PICKUP,  5, AI_PARKED,  -142.0f, -142.0f, 0,  1}, // Hospital lot
        {CAR_HATCH,   3, AI_PARKED,    52.0f, -112.0f, 1,  1}, // Respray lot
    };
    for (int i = 0; i < (int)MAX_CARS; i++) {
        spawnTrafficCar(i, initCars[i].m, initCars[i].col, initCars[i].ai,
                        initCars[i].x, initCars[i].z, initCars[i].ax, initCars[i].dir);
    }

    // Seed open-world pickups (cash stashes, medkits, ammo crates, body armor, street guns)
    const struct { uint8_t k; float x, z; int16_t v; } initPk[MAX_PICKUPS] = {
        {0, -115.0f,  -35.0f, 150}, // Cash near Walt's
        {2,  -60.0f,    0.0f,  24}, // Downtown ammo
        {1, -144.0f, -148.0f,  60}, // Hospital medkit
        {3,  114.0f, -148.0f,  50}, // Precinct armor
        {4,  -85.0f,  182.0f,  30}, // Harbor hidden SMG
        {5,  168.0f,   72.0f,   6}, // Sunset Shotgun stash
        {0,   12.0f,  172.0f, 250}, // Dockyard cash
        {0,  -24.0f,  -82.0f, 180}, // Alley cash
        {1,   72.0f,   12.0f,  50}, // Medkit
        {2,  -92.0f,   64.0f,  30}, // Market ammo
        {3,   12.0f,  -12.0f,  50}, // Plaza armor
        {0,  160.0f, -110.0f, 220}, // North cash
        {1,   -8.0f,  110.0f,  50}, // South medkit
        {2,  125.0f,  125.0f,  24}, // East ammo
    };
    for (int i = 0; i < (int)MAX_PICKUPS; i++) {
        pickups[i] = {true, initPk[i].k, initPk[i].x, initPk[i].z, initPk[i].v, 0};
    }

    // Reserve 8 cop slots (activated dynamically by wanted heat)
    for (int i = 0; i < (int)MAX_COPS; i++) {
        cops[i] = {false, i >= 5, PREC_X + (i - 4) * 3.0f, PREC_Z + 12.0f, 0.0f, 100.0f, -1, 0, 0};
    }
}

// ============================================================================
// Mission & World Job Logic (Shared Co-Op!)
// ============================================================================
static void rewardCrew(int32_t amount, const char* title, const char* line) {
    for (int i = 0; i < (int)MAX_PLAYERS; i++) {
        if (players[i].active) players[i].cash += amount;
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "%s (+$%d)", line, (int)amount);
    broadcastNotice(msg, title);
}

static void startMission(uint32_t now) {
    missionStep = 1;
    missionStartedMs = now;
    rayPinSec = 0.0f;
    // Reuse car slot 16 or 17 as mission vehicle so traffic stays full
    int slot = 16;
    if (cars[slot].driver >= 0 && cars[slot].driver < (int8_t)MAX_PLAYERS) slot = 17;
    missionCar = slot;

    switch (missionIdx) {
        case 0: // DAY THREE: Pickup at Walt's -> Harbor Export Docks
            spawnTrafficCar(slot, CAR_PICKUP, 5, AI_MISSION, WALT_X + 6.0f, WALT_Z + 5.0f, 1, 1);
            cars[slot].driver = -1;
            cars[slot].speed = 0.0f;
            broadcastNotice("Walt: Take my white Pickup to Harbor Row Docks.", "DAY THREE");
            break;
        case 1: // DALE'S WAGON: Green Wagon in Market Row -> Walt's Lot
            spawnTrafficCar(slot, CAR_WAGON, 7, AI_MISSION, -60.0f, 92.0f, 1, -1);
            cars[slot].driver = -1;
            cars[slot].speed = 0.0f;
            broadcastNotice("Walt: Grab Dale's green Wagon in Market Row. Bring it back.", "DALE'S WAGON");
            break;
        case 2: // SPIN CYCLE: Rob Market Laundromat -> Lose the cops
            missionCar = -1;
            shops[0].robbedUntilMs = 0; // Ensure Laundromat ready
            broadcastNotice("Walt: Rob the Market Row Laundromat, then lose the heat.", "SPIN CYCLE");
            break;
        case 3: // EXPORT QUALITY: Red SUV in Sunset Terrace -> Export Docks
            spawnTrafficCar(slot, CAR_SUV, 0, AI_MISSION, 120.0f, 64.0f, 0, -1);
            cars[slot].driver = -1;
            cars[slot].speed = 0.0f;
            broadcastNotice("Walt: Steal the red SUV in Sunset Terrace for the docks.", "EXPORT QUALITY");
            break;
        default: // RAY RUNS: Chase fleeing blue Hatchback
            spawnTrafficCar(slot, CAR_HATCH, 2, AI_FLEE, -120.0f, 30.0f, 1, 1);
            cars[slot].speed = 19.0f;
            broadcastNotice("Walt: Ray took my envelope in a blue Hatchback. Stop him!", "RAY RUNS");
            break;
    }
}

static void tickMission(float dt, uint32_t now) {
    if (missionStep == 0) return;

    if (missionIdx == 0 || missionIdx == 1 || missionIdx == 3) {
        if (missionCar < 0 || !cars[missionCar].active || cars[missionCar].aiMode == AI_WRECK) {
            broadcastNotice("Mission car wrecked! Return to Walt's Lot to retry.", "JOB BLOWN");
            missionStep = 0;
            missionCar = -1;
            return;
        }
        Car& mc = cars[missionCar];
        float destX = (missionIdx == 1) ? WALT_X : EXPORT_X;
        float destZ = (missionIdx == 1) ? WALT_Z : EXPORT_Z;
        bool humanDriving = (mc.driver >= 0 && mc.driver < (int8_t)MAX_PLAYERS);
        if (humanDriving && dist2D(mc.x, mc.z, destX, destZ) < 16.0f && fabsf(mc.speed) < 6.0f) {
            rewardCrew(MISSION_PAY[missionIdx], "JOB DONE", "Walt: Clean delivery. Your cut is wired.");
            missionIdx = (missionIdx + 1) % 5;
            missionStep = 0;
            missionCar = -1;
        }
    } else if (missionIdx == 2) {
        // Laundromat robbed?
        if (missionStep == 1 && shops[0].robbedUntilMs > now) {
            missionStep = 2;
            broadcastNotice("Laundromat hit! Lose the cops or hit Pay'n'Spray!", "ESCAPE HEAT");
        } else if (missionStep == 2) {
            uint8_t maxHeat = 0;
            for (int i = 0; i < (int)MAX_PLAYERS; i++) {
                if (players[i].active && players[i].heat > maxHeat) maxHeat = players[i].heat;
            }
            if (maxHeat == 0 || (now - missionStartedMs > 75000)) {
                rewardCrew(MISSION_PAY[2], "JOB DONE", "Walt: Clean getaway. Keep the quarters.");
                missionIdx = 3;
                missionStep = 0;
            }
        }
    } else if (missionIdx == 4) {
        if (missionCar < 0 || !cars[missionCar].active) {
            missionStep = 0;
            return;
        }
        Car& rc = cars[missionCar];
        bool playerNear = false;
        for (int i = 0; i < (int)MAX_PLAYERS; i++) {
            if (players[i].active && dist2D(players[i].x, players[i].z, rc.x, rc.z) < 28.0f) {
                playerNear = true;
            }
        }
        if (playerNear && fabsf(rc.speed) < 3.0f) rayPinSec += dt;
        else rayPinSec = fmaxf(0.0f, rayPinSec - dt * 0.5f);

        if (rc.hp < 580.0f || rayPinSec > 2.6f || (rc.driver >= 0 && rc.driver < (int8_t)MAX_PLAYERS)) {
            rewardCrew(MISSION_PAY[4], "PAROLE CLEARED", "Ray drops the envelope! Walt: We're square.");
            rc.aiMode = AI_PARKED;
            rc.speed = 0.0f;
            missionIdx = 0;
            missionStep = 0;
            missionCar = -1;
        }
    }
}

// ============================================================================
// Car & Police AI Simulation (20 Hz Authoritative)
// ============================================================================
static void explodeCar(int ci, uint32_t now) {
    Car& c = cars[ci];
    if (c.aiMode == AI_WRECK) return;
    c.aiMode = AI_WRECK;
    c.hp = 0.0f;
    c.speed = 0.0f;
    c.siren = false;
    c.wreckUntilMs = now + 22000;

    // Eject & damage driver/nearby players + cops
    if (c.driver >= 0 && c.driver < (int8_t)MAX_PLAYERS) {
        players[c.driver].carIdx = -1;
    }
    c.driver = -1;

    for (int i = 0; i < (int)MAX_PLAYERS; i++) {
        Player& p = players[i];
        if (!p.active || !p.alive) continue;
        float d = dist2D(p.x, p.z, c.x, c.z);
        if (d < 12.0f) {
            float dmg = (12.0f - d) * 8.5f;
            if (p.armor > 0) {
                float absorbed = fminf(p.armor, dmg * 0.6f);
                p.armor -= absorbed;
                dmg -= absorbed;
            }
            p.hp -= dmg;
            if (p.hp <= 0.0f) {
                p.hp = 0.0f;
                p.alive = false;
                p.downKind = 1;
                p.respawnAtMs = now + 4500;
                p.carIdx = -1;
            }
        }
    }
    for (int i = 0; i < (int)MAX_COPS; i++) {
        if (cops[i].active && dist2D(cops[i].x, cops[i].z, c.x, c.z) < 13.0f) {
            cops[i].active = false;
            cops[i].respawnAtMs = now + 9000;
        }
    }
    if (eventBuf) {
        snprintf(eventBuf, 256, "{\"t\":\"boom\",\"x\":%.1f,\"z\":%.1f,\"c\":%d}", c.x, c.z, ci);
        broadcastEvent(eventBuf);
    }
}

static void tickCars(float dt, uint32_t now, int hotPlayer) {
    for (int i = 0; i < (int)MAX_CARS; i++) {
        Car& c = cars[i];
        if (!c.active) continue;

        if (c.aiMode == AI_WRECK) {
            if (now >= c.wreckUntilMs) {
                // Respawn clean traffic car on road
                float rx = ((i % 5) - 2) * 60.0f;
                float rz = ((i / 5) - 1) * 60.0f;
                spawnTrafficCar(i, c.model, (c.colorIdx + 1) % 10,
                                (c.model == CAR_COP) ? AI_COP : AI_TRAFFIC,
                                rx + 3.5f, rz, i & 1, (i & 2) ? 1 : -1);
            }
            continue;
        }

        // Human driven cars update position via client input packets; server still enforces bounds & collision
        if (c.driver >= 0 && c.driver < (int8_t)MAX_PLAYERS) {
            pushOutOfBuildings(c.x, c.z, 1.8f);
            // Check Pay'n'Spray garage automatic repaint when driving slowly inside
            Player& dr = players[c.driver];
            if (dist2D(c.x, c.z, SPRAY_X, SPRAY_Z) < 10.0f && fabsf(c.speed) < 5.0f && (dr.heat > 0 || c.hp < 950.0f)) {
                int32_t fee = 100 + 100 * dr.heat;
                if (dr.cash >= fee) {
                    dr.cash -= fee;
                    dr.heat = 0;
                    dr.heatScore = 0.0f;
                    c.hp = 1000.0f;
                    if (c.model != CAR_COP && c.model != CAR_TAXI) {
                        c.colorIdx = (c.colorIdx + 3) % 10;
                    }
                    broadcastNotice("Pay'n'Spray: Fresh coat & clean plates. Heat cleared!", "RESPRAYED");
                }
            }
            continue;
        }

        if (c.aiMode == AI_PARKED || c.aiMode == AI_MISSION) {
            c.speed *= 0.9f;
            continue;
        }

        // AI Cop Car Chase
        if (c.aiMode == AI_COP && hotPlayer >= 0) {
            Player& tgt = players[hotPlayer];
            c.siren = true;
            float dx = tgt.x - c.x, dz = tgt.z - c.z;
            float d = sqrtf(dx * dx + dz * dz);
            float wantYaw = atan2f(dx, dz);
            float diff = wrapAngle(wantYaw - c.yaw);
            c.yaw = wrapAngle(c.yaw + clampf(diff, -2.4f * dt, 2.4f * dt));
            float targetSpd = (d > 14.0f) ? 21.0f : (d > 8.0f ? 10.0f : 0.0f);
            c.speed += (targetSpd - c.speed) * clampf(dt * 3.0f, 0.0f, 1.0f);
            c.x += sinf(c.yaw) * c.speed * dt;
            c.z += cosf(c.yaw) * c.speed * dt;
            pushOutOfBuildings(c.x, c.z, 1.8f);
            continue;
        } else if (c.aiMode == AI_COP) {
            c.siren = false;
        }

        // AI Traffic & Fleeing Mission Car follow city road grid + synced traffic lights
        float maxSpd = (c.aiMode == AI_FLEE) ? 21.5f : 11.5f;
        bool stopForLight = false;
        if (c.aiMode != AI_FLEE) {
            // Check proximity to nearest intersection along travel axis
            float posAlong = (c.laneAxis == 0) ? c.x : c.z;
            float nextInter = roundf(posAlong / 60.0f) * 60.0f;
            float distToInter = (nextInter - posAlong) * c.laneDir;
            bool redForMe = (c.laneAxis == 0) ? (lightPhase != 2) : (lightPhase != 0);
            if (redForMe && distToInter > 7.5f && distToInter < 16.0f) {
                stopForLight = true;
            }
            // Yield to any car or player directly ahead
            float fx = sinf(c.yaw), fz = cosf(c.yaw);
            for (int j = 0; j < (int)MAX_CARS; j++) {
                if (j == i || !cars[j].active) continue;
                float ox = cars[j].x - c.x, oz = cars[j].z - c.z;
                float fwd = ox * fx + oz * fz;
                float lat = fabsf(ox * fz - oz * fx);
                if (fwd > 0.0f && fwd < 11.5f && lat < 3.2f) {
                    stopForLight = true;
                    break;
                }
            }
        }

        float wantSpd = stopForLight ? 0.0f : maxSpd;
        c.speed += (wantSpd - c.speed) * clampf(dt * 3.5f, 0.0f, 1.0f);

        // Keep neatly on right-hand lane (+3.2m offset)
        float laneOff = 3.2f;
        if (c.laneAxis == 0) {
            c.yaw = (c.laneDir > 0) ? PI * 0.5f : -PI * 0.5f;
            float targetZ = c.laneCoord + (c.laneDir > 0 ? laneOff : -laneOff);
            c.z += (targetZ - c.z) * clampf(dt * 4.0f, 0.0f, 1.0f);
            c.x += c.laneDir * c.speed * dt;
            if (fabsf(c.x) > 184.0f) {
                c.laneDir = -c.laneDir;
                c.x = clampf(c.x, -182.0f, 182.0f);
            }
        } else {
            c.yaw = (c.laneDir > 0) ? 0.0f : PI;
            float targetX = c.laneCoord + (c.laneDir > 0 ? -laneOff : laneOff);
            c.x += (targetX - c.x) * clampf(dt * 4.0f, 0.0f, 1.0f);
            c.z += c.laneDir * c.speed * dt;
            if (c.z > 182.0f || c.z < -182.0f) {
                c.laneDir = -c.laneDir;
                c.z = clampf(c.z, -180.0f, 180.0f);
            }
        }

        // Occasional turn at intersections
        if (now >= c.nextTurnMs) {
            float rx = fabsf(c.x - roundf(c.x / 60.0f) * 60.0f);
            float rz = fabsf(c.z - roundf(c.z / 60.0f) * 60.0f);
            if (rx < 4.5f && rz < 4.5f) {
                c.laneAxis = 1 - c.laneAxis;
                c.laneDir = (random(0, 2) == 0) ? 1 : -1;
                c.laneCoord = (c.laneAxis == 0) ? snapRoad(c.z) : snapRoad(c.x);
                c.nextTurnMs = now + 4500 + random(0, 5000);
            }
        }
    }
}

static void tickCopsAndHeli(float dt, uint32_t now, int hotPlayer, uint8_t maxHeat) {
    int wantCops = 0;
    if (maxHeat >= 4) wantCops = 8;
    else if (maxHeat == 3) wantCops = 6;
    else if (maxHeat == 2) wantCops = 4;
    else if (maxHeat == 1) wantCops = 2;

    for (int i = 0; i < (int)MAX_COPS; i++) {
        Cop& cp = cops[i];
        if (i >= wantCops || hotPlayer < 0) {
            cp.active = false;
            continue;
        }
        Player& tgt = players[hotPlayer];
        if (!cp.active) {
            if (now < cp.respawnAtMs) continue;
            // Spawn around road perimeter 42..65m from wanted player
            float ang = (i * 1.15f) + (now * 0.001f);
            cp.x = clampf(tgt.x + sinf(ang) * 48.0f, -195.0f, 195.0f);
            cp.z = clampf(tgt.z + cosf(ang) * 48.0f, -195.0f, 190.0f);
            pushOutOfBuildings(cp.x, cp.z, 0.8f);
            cp.hp = cp.swat ? 135.0f : 90.0f;
            cp.active = true;
            cp.targetPlayer = hotPlayer;
            cp.nextFireMs = now + 1100;
        }

        float dx = tgt.x - cp.x, dz = tgt.z - cp.z;
        float d = sqrtf(dx * dx + dz * dz);
        cp.yaw = atan2f(dx, dz);

        // Respawn closer if target sped far away in a car
        if (d > 115.0f) {
            float ang = atan2f(dx, dz) + ((i & 1) ? 0.55f : -0.55f);
            cp.x = clampf(tgt.x + sinf(ang) * 52.0f, -195.0f, 195.0f);
            cp.z = clampf(tgt.z + cosf(ang) * 52.0f, -195.0f, 190.0f);
            pushOutOfBuildings(cp.x, cp.z, 0.8f);
            continue;
        }

        float moveSpd = (d > 14.0f) ? (cp.swat ? 7.2f : 6.2f) : (d > 4.0f && maxHeat == 1 ? 4.8f : 0.0f);
        if (moveSpd > 0.0f) {
            cp.x += (dx / d) * moveSpd * dt;
            cp.z += (dz / d) * moveSpd * dt;
            pushOutOfBuildings(cp.x, cp.z, 0.7f);
        }

        // BUSTED check on 1-2 stars when cop gets right up to on-foot player
        if (maxHeat <= 2 && tgt.carIdx < 0 && d < 3.4f && tgt.alive) {
            tgt.arrestProg += dt * 0.65f;
            if (tgt.arrestProg >= 1.0f) {
                tgt.alive = false;
                tgt.downKind = 2; // BUSTED
                tgt.heat = 0;
                tgt.heatScore = 0;
                tgt.cash = max((int32_t)0, tgt.cash - 150);
                tgt.respawnAtMs = now + 4200;
                tgt.arrestProg = 0.0f;
                broadcastNotice("Back in cuffs. Fine deducted ($150).", "BUSTED");
            }
        }

        // Shooting at 2+ stars (or 1 star if further away after crime)
        if (maxHeat >= 2 && d < 46.0f && now >= cp.nextFireMs && tgt.alive) {
            cp.nextFireMs = now + (cp.swat ? 420 : 880) + (i * 97) % 250;
            float hitChance = clampf(0.45f - d * 0.006f, 0.12f, 0.42f);
            if (tgt.carIdx >= 0) hitChance *= 0.45f;
            if (random(0, 100) < (int)(hitChance * 100.0f)) {
                float dmg = cp.swat ? 11.0f : 7.5f;
                if (tgt.armor > 0) {
                    float ab = fminf(tgt.armor, dmg * 0.65f);
                    tgt.armor -= ab;
                    dmg -= ab;
                }
                tgt.hp -= dmg;
                if (tgt.hp <= 0.0f) {
                    tgt.hp = 0.0f;
                    tgt.alive = false;
                    tgt.downKind = 1; // WASTED
                    tgt.heat = 0;
                    tgt.heatScore = 0;
                    tgt.carIdx = -1;
                    tgt.cash = max((int32_t)0, tgt.cash - 100);
                    tgt.respawnAtMs = now + 4500;
                }
            }
            if (eventBuf) {
                snprintf(eventBuf, 256, "{\"t\":\"shot\",\"ax\":%.1f,\"ay\":1.4,\"az\":%.1f,\"bx\":%.1f,\"by\":1.2,\"bz\":%.1f,\"w\":1}",
                         cp.x, cp.z, tgt.x, tgt.z);
                broadcastEvent(eventBuf);
            }
        }
    }

    // Police Helicopter activates at 3+ stars
    if (maxHeat >= 3 && hotPlayer >= 0) {
        Player& tgt = players[hotPlayer];
        if (!heli.active) {
            heli.active = true;
            heli.x = PREC_X;
            heli.y = 32.0f;
            heli.z = PREC_Z;
        }
        float orbitAng = now * 0.00055f;
        float gx = tgt.x + cosf(orbitAng) * 26.0f;
        float gz = tgt.z + sinf(orbitAng) * 26.0f;
        heli.x += (gx - heli.x) * clampf(dt * 1.4f, 0.0f, 1.0f);
        heli.z += (gz - heli.z) * clampf(dt * 1.4f, 0.0f, 1.0f);
        heli.y = 30.0f + sinf(now * 0.002f) * 1.6f;
        heli.yaw = atan2f(tgt.x - heli.x, tgt.z - heli.z);
        heli.spotX = tgt.x + sinf(now * 0.003f) * 3.0f;
        heli.spotZ = tgt.z + cosf(now * 0.003f) * 3.0f;
    } else {
        heli.active = false;
    }
}

// ============================================================================
// Combat & Interactions
// ============================================================================
static void handleFire(Player& p, float ox, float oy, float oz, float dx, float dy, float dz, uint32_t now) {
    if (!p.alive || p.carIdx >= 0) return;
    uint8_t w = p.weap < 4 ? p.weap : 0;
    if (now - p.lastShotMs < WEAPONS[w].fireMs) return;
    if (w > 0) {
        if (p.clip[w] == 0) return;
        p.clip[w]--;
    }
    p.lastShotMs = now;
    if (w > 0) addHeat(p, 3.5f, now);

    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (len < 0.001f) return;
    dx /= len; dy /= len; dz /= len;

    float bestT = WEAPONS[w].range;
    int hitCop = -1, hitCar = -1, hitPl = -1;

    // Ray check against cops
    for (int i = 0; i < (int)MAX_COPS; i++) {
        if (!cops[i].active) continue;
        float rx = cops[i].x - ox, ry = 1.1f - oy, rz = cops[i].z - oz;
        float t = rx * dx + ry * dy + rz * dz;
        if (t > 0.2f && t < bestT) {
            float px = rx - dx * t, py = ry - dy * t, pz = rz - dz * t;
            if (px * px + pz * pz < 1.15f && fabsf(py) < 1.25f) {
                bestT = t;
                hitCop = i;
                hitCar = -1;
                hitPl = -1;
            }
        }
    }

    // Ray check against cars
    for (int i = 0; i < (int)MAX_CARS; i++) {
        if (!cars[i].active || cars[i].aiMode == AI_WRECK) continue;
        float rx = cars[i].x - ox, ry = 0.9f - oy, rz = cars[i].z - oz;
        float t = rx * dx + ry * dy + rz * dz;
        if (t > 0.4f && t < bestT) {
            float px = rx - dx * t, py = ry - dy * t, pz = rz - dz * t;
            if (px * px + pz * pz < 4.8f && fabsf(py) < 1.4f) {
                bestT = t;
                hitCar = i;
                hitCop = -1;
                hitPl = -1;
            }
        }
    }

    // Ray check against other players (friendly-fire light / PvP enabled in open world)
    for (int i = 0; i < (int)MAX_PLAYERS; i++) {
        if (!players[i].active || !players[i].alive || &players[i] == &p) continue;
        float rx = players[i].x - ox, ry = 1.1f - oy, rz = players[i].z - oz;
        float t = rx * dx + ry * dy + rz * dz;
        if (t > 0.3f && t < bestT) {
            float px = rx - dx * t, py = ry - dy * t, pz = rz - dz * t;
            if (px * px + pz * pz < 1.0f && fabsf(py) < 1.2f) {
                bestT = t;
                hitPl = i;
                hitCop = -1;
                hitCar = -1;
            }
        }
    }

    if (hitCop >= 0) {
        cops[hitCop].hp -= WEAPONS[w].dmg;
        addHeat(p, 16.0f, now);
        if (cops[hitCop].hp <= 0.0f) {
            cops[hitCop].active = false;
            cops[hitCop].respawnAtMs = now + 7000;
            p.kills++;
            p.cash += 85;
            addHeat(p, 22.0f, now);
        }
    } else if (hitCar >= 0) {
        cars[hitCar].hp -= WEAPONS[w].dmg * 4.5f;
        addHeat(p, 6.0f, now);
        if (cars[hitCar].hp <= 0.0f) {
            explodeCar(hitCar, now);
            addHeat(p, 28.0f, now);
        }
    } else if (hitPl >= 0) {
        Player& vp = players[hitPl];
        float dmg = WEAPONS[w].dmg * 0.65f;
        if (vp.armor > 0) {
            float ab = fminf(vp.armor, dmg * 0.6f);
            vp.armor -= ab;
            dmg -= ab;
        }
        vp.hp -= dmg;
        addHeat(p, 14.0f, now);
        if (vp.hp <= 0.0f) {
            vp.hp = 0.0f;
            vp.alive = false;
            vp.downKind = 1;
            vp.carIdx = -1;
            vp.respawnAtMs = now + 4500;
            p.kills++;
            p.cash += 120;
        }
    }

    if (eventBuf) {
        float bx = ox + dx * bestT, by = oy + dy * bestT, bz = oz + dz * bestT;
        snprintf(eventBuf, 256, "{\"t\":\"shot\",\"ax\":%.1f,\"ay\":%.1f,\"az\":%.1f,\"bx\":%.1f,\"by\":%.1f,\"bz\":%.1f,\"w\":%u}",
                 ox, oy, oz, bx, by, bz, (unsigned)w);
        broadcastEvent(eventBuf);
    }
}

static void handleInteract(Player& p, int itemIdx, uint32_t now) {
    if (!p.alive) return;

    // 1. Walt's Lot -> Start next shared story mission
    if (dist2D(p.x, p.z, WALT_X, WALT_Z) < 12.0f && missionStep == 0) {
        startMission(now);
        return;
    }

    // 2. Pawn Kings Gun Shop
    if (dist2D(p.x, p.z, PAWN_X, PAWN_Z) < 10.0f) {
        const int32_t prices[5] = {350, 1200, 900, 120, 400};
        const char* names[5] = {"Pistol", "SMG", "Shotgun", "Ammo Pack", "Body Armor"};
        int idx = (itemIdx >= 0 && itemIdx < 5) ? itemIdx : 3;
        if (p.cash < prices[idx]) {
            broadcastNotice("Pawn Kings: Not enough cash for that item.");
            return;
        }
        p.cash -= prices[idx];
        if (idx == 0) { p.ownedMask |= (1 << W_PISTOL); p.clip[W_PISTOL] = 12; p.reserve[W_PISTOL] += 48; p.weap = W_PISTOL; }
        else if (idx == 1) { p.ownedMask |= (1 << W_SMG); p.clip[W_SMG] = 30; p.reserve[W_SMG] += 120; p.weap = W_SMG; }
        else if (idx == 2) { p.ownedMask |= (1 << W_SHOTGUN); p.clip[W_SHOTGUN] = 6; p.reserve[W_SHOTGUN] += 24; p.weap = W_SHOTGUN; }
        else if (idx == 3) { p.reserve[W_PISTOL] += 36; p.reserve[W_SMG] += 90; p.reserve[W_SHOTGUN] += 18; }
        else if (idx == 4) { p.armor = 100.0f; }
        char m[96];
        snprintf(m, sizeof(m), "%s bought %s (-$%d)", p.name, names[idx], (int)prices[idx]);
        broadcastNotice(m);
        return;
    }

    // 3. Robbable Shops (Market Laundromat, Deli, Liquor, Sunset Mart)
    for (int i = 0; i < (int)MAX_SHOPS; i++) {
        if (dist2D(p.x, p.z, shops[i].x, shops[i].z) < 10.0f) {
            if (shops[i].robbedUntilMs > now) {
                broadcastNotice("Register is already cleaned out. Try another block.");
                return;
            }
            shops[i].robbedUntilMs = now + 95000;
            p.cash += shops[i].payout;
            addHeat(p, 30.0f, now);
            char m[120];
            snprintf(m, sizeof(m), "%s robbed %s! +$%d — Police alerted!", p.name, shops[i].name, (int)shops[i].payout);
            broadcastNotice(m, "ROBBERY");
            return;
        }
    }

    // 4. Export Docks -> Sell any stolen car (outside active delivery mission)
    if (p.carIdx >= 0 && dist2D(p.x, p.z, EXPORT_X, EXPORT_Z) < 16.0f && missionStep == 0) {
        Car& c = cars[p.carIdx];
        int32_t pay = (c.model == CAR_SUV || c.model == CAR_OFFROAD) ? 400 : 240;
        p.cash += pay;
        p.carIdx = -1;
        c.driver = -1;
        c.aiMode = AI_WRECK;
        c.wreckUntilMs = now + 4000;
        char m[96];
        snprintf(m, sizeof(m), "Export Docks paid +$%d for the hot ride!", (int)pay);
        broadcastNotice(m, "EXPORTED");
    }
}

// ============================================================================
// Incoming Client Messages
// ============================================================================
static void processRxMsg(const RxMsg& msg, uint32_t now) {
    char typ[16] = {0};
    if (!extractStr(msg.data, "t", typ, sizeof(typ))) return;

    int pi = findPlayerByClient(msg.clientId);
    if (strcmp(typ, "join") == 0) {
        if (pi < 0) {
            for (int i = 0; i < (int)MAX_PLAYERS; i++) {
                if (!players[i].active) { pi = i; break; }
            }
        }
        if (pi < 0) return;
        Player& p = players[pi];
        memset(&p, 0, sizeof(p));
        p.active = true;
        p.clientId = msg.clientId;
        if (!extractStr(msg.data, "n", p.name, sizeof(p.name)) || p.name[0] == '\0') {
            snprintf(p.name, sizeof(p.name), "Parolee%d", pi + 1);
        }
        p.colorIdx = pi % 6;
        p.x = WALT_X + (pi - 2) * 3.0f;
        p.y = 0.0f;
        p.z = WALT_Z + 9.0f;
        p.yaw = 0.0f;
        p.carIdx = -1;
        p.hp = 100.0f;
        p.armor = 25.0f;
        p.cash = 350;
        p.weap = W_PISTOL;
        p.ownedMask = (1 << W_FIST) | (1 << W_PISTOL);
        p.clip[W_PISTOL] = 12;
        p.reserve[W_PISTOL] = 48;
        p.alive = true;

        char welcome[128];
        snprintf(welcome, sizeof(welcome), "{\"t\":\"you\",\"id\":%d}", pi);
        ws.text(msg.clientId, welcome);
        char joinMsg[96];
        snprintf(joinMsg, sizeof(joinMsg), "%s arrived in the city on parole.", p.name);
        broadcastNotice(joinMsg);
        return;
    }

    if (pi < 0) return;
    Player& p = players[pi];

    if (strcmp(typ, "u") == 0 && p.alive) {
        float nx = p.x, ny = p.y, nz = p.z, nyaw = p.yaw, npitch = p.pitch;
        int st = p.stance, wp = p.weap;
        extractFloat(msg.data, "x", nx);
        extractFloat(msg.data, "y", ny);
        extractFloat(msg.data, "z", nz);
        extractFloat(msg.data, "a", nyaw);
        extractFloat(msg.data, "p", npitch);
        extractInt(msg.data, "s", st);
        extractInt(msg.data, "w", wp);

        p.x = clampf(nx, -WORLD_LIMIT, WORLD_LIMIT);
        p.y = clampf(ny, 0.0f, 8.0f);
        p.z = clampf(nz, -WORLD_LIMIT, WATER_Z - 1.2f);
        pushOutOfBuildings(p.x, p.z, 0.55f);
        p.yaw = nyaw;
        p.pitch = clampf(npitch, -1.2f, 1.2f);
        p.stance = (uint8_t)(st & 1);
        if (wp >= 0 && wp < 4 && (p.ownedMask & (1 << wp))) p.weap = (uint8_t)wp;

        // If driving a car, sync vehicle physics from driver cleanly
        if (p.carIdx >= 0 && p.carIdx < (int8_t)MAX_CARS) {
            Car& c = cars[p.carIdx];
            if (c.active && c.driver == pi) {
                float cx = c.x, cz = c.z, cyaw = c.yaw, cspd = c.speed, cstr = c.steer;
                extractFloat(msg.data, "cx", cx);
                extractFloat(msg.data, "cz", cz);
                extractFloat(msg.data, "ca", cyaw);
                extractFloat(msg.data, "cs", cspd);
                extractFloat(msg.data, "ct", cstr);
                c.x = clampf(cx, -WORLD_LIMIT, WORLD_LIMIT);
                c.z = clampf(cz, -WORLD_LIMIT, WATER_Z - 1.5f);
                pushOutOfBuildings(c.x, c.z, 1.8f);
                c.yaw = cyaw;
                c.speed = clampf(cspd, -16.0f, 34.0f);
                c.steer = clampf(cstr, -0.7f, 0.7f);
                p.x = c.x;
                p.z = c.z;
                p.y = 0.6f;

                // Ramming cops or fleeing cars deals damage
                if (fabsf(c.speed) > 9.0f) {
                    for (int k = 0; k < (int)MAX_COPS; k++) {
                        if (cops[k].active && dist2D(c.x, c.z, cops[k].x, cops[k].z) < 2.8f) {
                            cops[k].active = false;
                            cops[k].respawnAtMs = now + 7000;
                            p.kills++;
                            addHeat(p, 20.0f, now);
                        }
                    }
                    for (int k = 0; k < (int)MAX_CARS; k++) {
                        if (k == p.carIdx || !cars[k].active || cars[k].aiMode == AI_WRECK) continue;
                        if (dist2D(c.x, c.z, cars[k].x, cars[k].z) < 3.6f) {
                            cars[k].hp -= fabsf(c.speed) * 6.0f;
                            c.hp -= fabsf(c.speed) * 2.5f;
                            if (cars[k].hp <= 0.0f) explodeCar(k, now);
                            if (c.hp <= 0.0f) explodeCar(p.carIdx, now);
                        }
                    }
                }
            }
        }
    } else if (strcmp(typ, "car") == 0 && p.alive) {
        if (p.carIdx >= 0) {
            // Exit car
            Car& c = cars[p.carIdx];
            if (c.driver == pi) {
                c.driver = -1;
                if (c.aiMode != AI_MISSION && c.aiMode != AI_WRECK) c.aiMode = AI_PARKED;
            }
            p.x = c.x + cosf(c.yaw) * 2.5f;
            p.z = c.z - sinf(c.yaw) * 2.5f;
            p.y = 0.0f;
            pushOutOfBuildings(p.x, p.z, 0.6f);
            p.carIdx = -1;
        } else {
            // Enter nearest empty/stealable car within 5.5m
            int best = -1;
            float bd = 5.6f;
            for (int i = 0; i < (int)MAX_CARS; i++) {
                if (!cars[i].active || cars[i].aiMode == AI_WRECK) continue;
                if (cars[i].driver >= 0 && cars[i].driver < (int8_t)MAX_PLAYERS) continue;
                float d = dist2D(p.x, p.z, cars[i].x, cars[i].z);
                if (d < bd) { bd = d; best = i; }
            }
            if (best >= 0) {
                Car& c = cars[best];
                if (c.aiMode == AI_TRAFFIC || c.aiMode == AI_COP) {
                    addHeat(p, c.model == CAR_COP ? 18.0f : 7.0f, now);
                }
                c.driver = pi;
                p.carIdx = best;
                p.x = c.x;
                p.z = c.z;
            }
        }
    } else if (strcmp(typ, "fire") == 0) {
        float ox = p.x, oy = 1.45f, oz = p.z, dx = sinf(p.yaw), dy = 0.0f, dz = cosf(p.yaw);
        extractFloat(msg.data, "ox", ox);
        extractFloat(msg.data, "oy", oy);
        extractFloat(msg.data, "oz", oz);
        extractFloat(msg.data, "dx", dx);
        extractFloat(msg.data, "dy", dy);
        extractFloat(msg.data, "dz", dz);
        handleFire(p, ox, oy, oz, dx, dy, dz, now);
    } else if (strcmp(typ, "rel") == 0) {
        uint8_t w = p.weap;
        if (w > 0 && w < 4) {
            uint16_t need = WEAPONS[w].clipMax - p.clip[w];
            uint16_t take = min(need, p.reserve[w]);
            p.clip[w] += take;
            p.reserve[w] -= take;
        }
    } else if (strcmp(typ, "horn") == 0 && p.carIdx >= 0) {
        Car& c = cars[p.carIdx];
        if (c.model == CAR_COP) c.siren = !c.siren;
        else c.hornUntilMs = now + 500;
        if (eventBuf) {
            snprintf(eventBuf, 128, "{\"t\":\"horn\",\"c\":%d,\"s\":%d}", (int)p.carIdx, c.siren ? 1 : 0);
            broadcastEvent(eventBuf);
        }
    } else if (strcmp(typ, "act") == 0) {
        int item = -1;
        extractInt(msg.data, "i", item);
        handleInteract(p, item, now);
    } else if (strcmp(typ, "time") == 0) {
        worldTimeHr = fmodf(worldTimeHr + 4.0f, 24.0f);
    }
}

// ============================================================================
// World Snapshot Serialization (Synced Across All Tablets & PCs)
// ============================================================================
static void broadcastSnapshot(uint32_t now) {
    if (!jsonBuf || ws.count() == 0) return;

    int pos = 0;
    auto append = [&](const char* fmt, ...) {
        if (pos >= (int)JSON_CAP - 128) return;
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(jsonBuf + pos, JSON_CAP - pos, fmt, ap);
        va_end(ap);
        if (n > 0) pos += min(n, (int)JSON_CAP - pos - 1);
    };

    // Mission objective coordinates & label
    float mx = WALT_X, mz = WALT_Z;
    const char* mobj = "Visit Walt's Lot (W) to start a job";
    if (missionStep > 0) {
        if (missionIdx == 0) {
            bool inCar = (missionCar >= 0 && cars[missionCar].driver >= 0 && cars[missionCar].driver < (int8_t)MAX_PLAYERS);
            mx = inCar ? EXPORT_X : (missionCar >= 0 ? cars[missionCar].x : WALT_X);
            mz = inCar ? EXPORT_Z : (missionCar >= 0 ? cars[missionCar].z : WALT_Z);
            mobj = inCar ? "Deliver Walt's Pickup to Harbor Row Docks" : "Get in Walt's white Pickup at the lot";
        } else if (missionIdx == 1) {
            bool inCar = (missionCar >= 0 && cars[missionCar].driver >= 0 && cars[missionCar].driver < (int8_t)MAX_PLAYERS);
            mx = inCar ? WALT_X : (missionCar >= 0 ? cars[missionCar].x : -60.0f);
            mz = inCar ? WALT_Z : (missionCar >= 0 ? cars[missionCar].z : 92.0f);
            mobj = inCar ? "Drive Dale's green Wagon back to Walt's" : "Steal Dale's green Wagon in Market Row";
        } else if (missionIdx == 2) {
            mx = (missionStep == 1) ? shops[0].x : SPRAY_X;
            mz = (missionStep == 1) ? shops[0].z : SPRAY_Z;
            mobj = (missionStep == 1) ? "Rob Market Row Laundromat (Press B)" : "Lose the cops or hit Pay'n'Spray";
        } else if (missionIdx == 3) {
            bool inCar = (missionCar >= 0 && cars[missionCar].driver >= 0 && cars[missionCar].driver < (int8_t)MAX_PLAYERS);
            mx = inCar ? EXPORT_X : (missionCar >= 0 ? cars[missionCar].x : 120.0f);
            mz = inCar ? EXPORT_Z : (missionCar >= 0 ? cars[missionCar].z : 64.0f);
            mobj = inCar ? "Deliver red SUV to Export Docks" : "Steal red SUV in Sunset Terrace";
        } else {
            mx = (missionCar >= 0) ? cars[missionCar].x : -120.0f;
            mz = (missionCar >= 0) ? cars[missionCar].z : 30.0f;
            mobj = "Chase & stop Ray's fleeing blue Hatchback!";
        }
    }

    append("{\"t\":\"s\",\"hr\":%.2f,\"lp\":%u,\"mi\":%u,\"ms\":%u,\"mt\":\"%s\",\"mo\":\"%s\",\"mx\":%.1f,\"mz\":%.1f,\"mc\":%d,",
           worldTimeHr, (unsigned)lightPhase, (unsigned)missionIdx, (unsigned)missionStep,
           MISSION_TITLES[missionIdx], mobj, mx, mz, (int)missionCar);

    // Players
    append("\"p\":[");
    bool first = true;
    for (int i = 0; i < (int)MAX_PLAYERS; i++) {
        Player& p = players[i];
        if (!p.active) continue;
        if (!first) append(",");
        first = false;
        append("{\"i\":%d,\"n\":\"%s\",\"c\":%u,\"x\":%.1f,\"y\":%.1f,\"z\":%.1f,\"a\":%.2f,\"st\":%u,\"ci\":%d,\"hp\":%d,\"ar\":%d,\"$\":%d,\"w\":%u,\"om\":%u,\"cl\":%u,\"rs\":%u,\"ht\":%u,\"k\":%u,\"al\":%d,\"dk\":%u}",
               i, p.name, (unsigned)p.colorIdx, p.x, p.y, p.z, p.yaw, (unsigned)p.stance, (int)p.carIdx,
               (int)p.hp, (int)p.armor, (int)p.cash, (unsigned)p.weap, (unsigned)p.ownedMask,
               (unsigned)p.clip[p.weap], (unsigned)p.reserve[p.weap], (unsigned)p.heat,
               (unsigned)p.kills, p.alive ? 1 : 0, (unsigned)p.downKind);
    }

    // Cars
    append("],\"c\":[");
    first = true;
    for (int i = 0; i < (int)MAX_CARS; i++) {
        Car& c = cars[i];
        if (!c.active) continue;
        if (!first) append(",");
        first = false;
        append("[%d,%u,%u,%.1f,%.1f,%.2f,%.1f,%.2f,%d,%d,%u,%d]",
               i, (unsigned)c.model, (unsigned)c.colorIdx, c.x, c.z, c.yaw, c.speed, c.steer,
               (int)c.hp, (int)c.driver, (unsigned)c.aiMode, c.siren ? 1 : 0);
    }

    // Cops
    append("],\"cp\":[");
    first = true;
    for (int i = 0; i < (int)MAX_COPS; i++) {
        if (!cops[i].active) continue;
        if (!first) append(",");
        first = false;
        append("[%d,%.1f,%.1f,%.2f,%d]", i, cops[i].x, cops[i].z, cops[i].yaw, cops[i].swat ? 1 : 0);
    }

    // Helicopter
    append("],\"h\":[%d,%.1f,%.1f,%.1f,%.2f,%.1f,%.1f],\"pk\":[",
           heli.active ? 1 : 0, heli.x, heli.y, heli.z, heli.yaw, heli.spotX, heli.spotZ);

    // Pickups
    first = true;
    for (int i = 0; i < (int)MAX_PICKUPS; i++) {
        if (!pickups[i].active) continue;
        if (!first) append(",");
        first = false;
        append("[%d,%u,%.1f,%.1f]", i, (unsigned)pickups[i].kind, pickups[i].x, pickups[i].z);
    }

    // Shop robbery readiness bitmask
    uint8_t shopReadyMask = 0;
    for (int i = 0; i < (int)MAX_SHOPS; i++) {
        if (shops[i].robbedUntilMs <= now) shopReadyMask |= (1 << i);
    }
    append("],\"sr\":%u}", (unsigned)shopReadyMask);

    ws.textAll(jsonBuf, pos);
}

// ============================================================================
// WebSocket & HTTP Callbacks
// ============================================================================
static void onWsEvent(AsyncWebSocket* s, AsyncWebSocketClient* client, AwsEventType type,
                      void* arg, uint8_t* data, size_t len) {
    if (type == WS_EVT_DISCONNECT) {
        int pi = findPlayerByClient(client->id());
        if (pi >= 0) {
            if (players[pi].carIdx >= 0 && cars[players[pi].carIdx].driver == pi) {
                cars[players[pi].carIdx].driver = -1;
                cars[players[pi].carIdx].aiMode = AI_PARKED;
            }
            players[pi].active = false;
        }
    } else if (type == WS_EVT_DATA) {
        AwsFrameInfo* info = (AwsFrameInfo*)arg;
        if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
            portENTER_CRITICAL(&qMux);
            size_t next = (qHead + 1) % MSG_Q_CAP;
            if (next != qTail) {
                rxQ[qHead].clientId = client->id();
                size_t copyLen = min(len, MSG_MAX_LEN - 1);
                memcpy(rxQ[qHead].data, data, copyLen);
                rxQ[qHead].data[copyLen] = '\0';
                qHead = next;
            }
            portEXIT_CRITICAL(&qMux);
        }
    }
}

void setup() {
    Serial.begin(115200);
    delay(150);
    Serial.println("\n[OUTONPAROLE-S3] Booting Open-World Crime Server...");

    jsonBuf = (char*)heap_caps_malloc(JSON_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jsonBuf) jsonBuf = (char*)malloc(JSON_CAP);
    eventBuf = (char*)malloc(512);

    initWorld();

    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
    WiFi.softAP(AP_SSID, nullptr, 6, 0, 8);
    dnsServer.start(53, "*", AP_IP);
    MDNS.begin(MDNS_HOST);

    ws.onEvent(onWsEvent);
    server.addHandler(&ws);

    auto serveGame = [](AsyncWebServerRequest* req) {
        AsyncWebServerResponse* res = req->beginResponse_P(200, "text/html; charset=utf-8", WEBPAGE_GZ, WEBPAGE_GZ_LEN);
        res->addHeader("Content-Encoding", "gzip");
        res->addHeader("Cache-Control", "no-cache");
        req->send(res);
    };
    server.on("/", HTTP_GET, serveGame);
    server.onNotFound(serveGame);
    server.begin();

    Serial.printf("[OUTONPAROLE-S3] SoftAP '%s' @ http://%s (raw %u B -> gz %u B)\n",
                  AP_SSID, WiFi.softAPIP().toString().c_str(),
                  (unsigned)WEBPAGE_RAW_LEN, (unsigned)WEBPAGE_GZ_LEN);
    lastTickMs = millis();
    lastSnapMs = millis();
}

void loop() {
    dnsServer.processNextRequest();
    ws.cleanupClients();

    uint32_t now = millis();

    // Drain queued WebSocket RX messages cleanly on main core
    while (true) {
        RxMsg item;
        bool has = false;
        portENTER_CRITICAL(&qMux);
        if (qTail != qHead) {
            item = rxQ[qTail];
            qTail = (qTail + 1) % MSG_Q_CAP;
            has = true;
        }
        portEXIT_CRITICAL(&qMux);
        if (!has) break;
        processRxMsg(item, now);
    }

    // 20 Hz World Simulation
    if (now - lastTickMs >= 50) {
        float dt = clampf((now - lastTickMs) * 0.001f, 0.01f, 0.1f);
        lastTickMs = now;

        // World clock: 24 in-game hours every 360 seconds (6 min day/night cycle)
        worldTimeHr = fmodf(worldTimeHr + dt * (24.0f / 360.0f), 24.0f);

        // Traffic lights cycle: Green 9s -> Yellow 2.5s -> Switch
        uint32_t phaseDur = (lightPhase & 1) ? 2500 : 9000;
        if (now - lightTimerMs >= phaseDur) {
            lightPhase = (lightPhase + 1) & 3;
            lightTimerMs = now;
        }

        // Player respawns, heat decay, pickups
        int hotPlayer = -1;
        uint8_t maxHeat = 0;
        for (int i = 0; i < (int)MAX_PLAYERS; i++) {
            Player& p = players[i];
            if (!p.active) continue;

            if (!p.alive && now >= p.respawnAtMs) {
                p.alive = true;
                p.hp = 100.0f;
                p.carIdx = -1;
                p.x = (p.downKind == 2) ? PREC_X : HOSP_X;
                p.z = (p.downKind == 2) ? PREC_Z + 10.0f : HOSP_Z + 10.0f;
                p.y = 0.0f;
                p.downKind = 0;
                p.arrestProg = 0.0f;
            }

            if (p.alive && p.heat > 0) {
                // Cool down wanted heat if no new crime for 18s and far from cops
                bool copClose = false;
                for (int k = 0; k < (int)MAX_COPS; k++) {
                    if (cops[k].active && dist2D(p.x, p.z, cops[k].x, cops[k].z) < 34.0f) {
                        copClose = true;
                        break;
                    }
                }
                if (!copClose && (now - p.lastCrimeMs > 16000)) {
                    p.heatScore = fmaxf(0.0f, p.heatScore - dt * 5.2f);
                    if (p.heatScore < 4.0f) p.heat = 0;
                    else if (p.heatScore < 20.0f && p.heat > 1) p.heat = 1;
                    else if (p.heatScore < 46.0f && p.heat > 2) p.heat = 2;
                }
                if (p.heat > maxHeat) {
                    maxHeat = p.heat;
                    hotPlayer = i;
                }
            }

            // World pickups collection
            if (p.alive) {
                for (int k = 0; k < (int)MAX_PICKUPS; k++) {
                    Pickup& pk = pickups[k];
                    if (!pk.active) continue;
                    if (dist2D(p.x, p.z, pk.x, pk.z) < 2.6f) {
                        pk.active = false;
                        pk.respawnAtMs = now + 45000;
                        if (pk.kind == 0) p.cash += pk.value;
                        else if (pk.kind == 1) p.hp = fminf(100.0f, p.hp + pk.value);
                        else if (pk.kind == 2) { p.reserve[W_PISTOL] += 24; p.reserve[W_SMG] += 60; p.reserve[W_SHOTGUN] += 12; }
                        else if (pk.kind == 3) p.armor = 100.0f;
                        else if (pk.kind == 4) { p.ownedMask |= (1 << W_SMG); p.clip[W_SMG] = 30; p.reserve[W_SMG] += 90; p.weap = W_SMG; }
                        else if (pk.kind == 5) { p.ownedMask |= (1 << W_SHOTGUN); p.clip[W_SHOTGUN] = 6; p.reserve[W_SHOTGUN] += 18; p.weap = W_SHOTGUN; }
                        if (eventBuf) {
                            snprintf(eventBuf, 128, "{\"t\":\"pk\",\"k\":%u,\"p\":%d}", (unsigned)pk.kind, i);
                            broadcastEvent(eventBuf);
                        }
                    }
                }
            }
        }

        // Respawn collected pickups
        for (int k = 0; k < (int)MAX_PICKUPS; k++) {
            if (!pickups[k].active && now >= pickups[k].respawnAtMs) {
                pickups[k].active = true;
            }
        }

        tickCars(dt, now, hotPlayer);
        tickCopsAndHeli(dt, now, hotPlayer, maxHeat);
        tickMission(dt, now);
    }

    // 14 Hz Synced World State Broadcast (~72ms interval for super smooth multiplayer on Wi-Fi SoftAP)
    if (now - lastSnapMs >= 72) {
        lastSnapMs = now;
        broadcastSnapshot(now);
    }
}
