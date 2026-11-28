#include "net.h"
#include "city.h"
#include "combat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#define NET_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define NET_EXPORT
#endif

static NetPeer peers[NET_MAX_PEERS];
static int my_net_id = -1;
static char my_net_name[16] = "Parolee";
static float send_acc = 0.0f;
static float world_sync_acc = 0.0f;
static bool suppress_net_boom = false;

static const Color PEER_SHIRTS[6] = {
    { 240, 148, 32, 255 },
    { 48, 188, 240, 255 },
    { 236, 72, 118, 255 },
    { 54, 212, 132, 255 },
    { 178, 110, 248, 255 },
    { 244, 218, 66, 255 },
};

static NetPeer *peer_slot(int id, bool create)
{
    for (int i = 0; i < NET_MAX_PEERS; i++)
        if (peers[i].active && peers[i].id == id) return &peers[i];
    if (!create) return NULL;
    for (int i = 0; i < NET_MAX_PEERS; i++) {
        if (!peers[i].active) {
            memset(&peers[i], 0, sizeof peers[i]);
            peers[i].active = true;
            peers[i].id = id;
            snprintf(peers[i].name, sizeof peers[i].name, "Crew%d", id + 1);
            peers[i].body = id % BODY_COUNT;
            peers[i].hair = id % HAIR_COUNT;
            peers[i].pal[R_SKIN]  = (Color){ 216, 174, 140, 255 };
            peers[i].pal[R_SHIRT] = PEER_SHIRTS[id % 6];
            peers[i].pal[R_PANTS] = (Color){ 42, 48, 62, 255 };
            peers[i].pal[R_SHOES] = (Color){ 32, 32, 36, 255 };
            peers[i].pal[R_HAIR]  = (Color){ 38, 30, 24, 255 };
            peers[i].pal[R_EYES]  = (Color){ 24, 28, 34, 255 };
            peers[i].car_paint    = PEER_SHIRTS[id % 6];
            return &peers[i];
        }
    }
    return NULL;
}

static float angle_lerp(float a, float b, float t)
{
    float d = fmodf(b - a + PI, 2 * PI);
    if (d < 0) d += 2 * PI;
    d -= PI;
    return a + d * t;
}

// ---- JS -> C WebSocket RX Entrypoints

NET_EXPORT void net_set_self_id(int id)
{
    my_net_id = id;
}

NET_EXPORT void net_set_name(const char *name)
{
    if (!name || !name[0]) return;
    snprintf(my_net_name, sizeof my_net_name, "%.14s", name);
}

NET_EXPORT void net_rx_peer(int id, const char *name, float x, float y, float z, float yaw, float pitch,
                            int anim, int weapon, int in_car, int car_model, int r, int g, int b,
                            float car_spd, float car_steer, int siren, int horn, int pheat)
{
    if (id == my_net_id) return;
    NetPeer *pr = peer_slot(id, true);
    if (!pr) return;
    if (name && name[0]) snprintf(pr->name, sizeof pr->name, "%.14s", name);
    bool fresh = (game_s - pr->last_rx_s > 2.0f) || (pr->last_rx_s == 0.0f);
    pr->target_pos = (Vector3){ x, y, z };
    pr->target_yaw = yaw;
    if (fresh) {
        pr->pos = pr->target_pos;
        pr->yaw = yaw;
    }
    pr->aim_pitch = pitch;
    pr->anim = (anim >= 0 && anim < A_COUNT) ? anim : A_IDLE;
    pr->weapon = (weapon >= 0 && weapon < W_COUNT) ? weapon : W_FIST;
    pr->in_car = in_car;
    pr->car_model = (car_model >= 0 && car_model < CAR_MODELS) ? car_model : CAR_SEDAN;
    pr->car_paint = (Color){ (unsigned char)r, (unsigned char)g, (unsigned char)b, 255 };
    pr->car_speed = car_spd;
    pr->car_steer = car_steer;
    pr->siren = siren != 0;
    if (horn && !pr->horn) sfx(S_CRASH_SMALL, pr->pos, 0.35f, 1.35f);
    pr->horn = horn != 0;
    pr->heat = pheat;
    pr->last_rx_s = game_s;
}

NET_EXPORT void net_rx_leave(int id)
{
    NetPeer *pr = peer_slot(id, false);
    if (pr) pr->active = false;
}

NET_EXPORT void net_rx_world(float clock_sec, float hours)
{
    world_sync_clock(clock_sec, hours);
}

NET_EXPORT void net_rx_shot(int from_id, float ax, float ay, float az, float bx, float by, float bz, int weapon)
{
    if (from_id == my_net_id) return;
    Vector3 a = { ax, ay, az }, b = { bx, by, bz };
    fx_tracer(a, b);
    fx_burst(FX_MUZZLE, a, Vector3Normalize(Vector3Subtract(b, a)), 4);
    int sid = weapon == W_SHOTGUN ? S_SHOTGUN : weapon == W_SMG ? S_SMG : S_PISTOL;
    sfx(sid, a, 0.9f, 1.0f);
    ped_alarm(a, 55.0f, -1);

    // Check PvP / friendly hit against local player
    Vector3 pl = Vector3Add(peds[PLAYER].pos, (Vector3){ 0, 1.1f, 0 });
    Vector3 ab = Vector3Subtract(b, a);
    float len = Vector3Length(ab);
    if (len > 0.2f && mode == MODE_PLAY) {
        Vector3 d = Vector3Scale(ab, 1.0f / len);
        float t = Clamp(Vector3DotProduct(Vector3Subtract(pl, a), d), 0, len);
        Vector3 closest = Vector3Add(a, Vector3Scale(d, t));
        if (Vector3Distance(closest, pl) < 0.75f) {
            float dmg = weapon == W_SHOTGUN ? 22.0f : weapon == W_SMG ? 8.0f : 14.0f;
            ped_damage(PLAYER, dmg, Vector3Scale(d, 4.0f), -1, weapon);
        }
    }
}

NET_EXPORT void net_rx_boom(int from_id, float x, float y, float z, float radius)
{
    if (from_id == my_net_id) return;
    suppress_net_boom = true;
    explode((Vector3){ x, y, z }, radius > 1.0f ? radius : 10.0f, -1);
    suppress_net_boom = false;
}

NET_EXPORT void net_rx_msg(const char *msg, const char *big)
{
    if (msg && msg[0]) hud_msg(msg, 3.8f);
    if (big && big[0]) hud_big(big, 2.8f);
}

// ---- Outbound C -> JS WebSocket Calls

void net_init(void)
{
    memset(peers, 0, sizeof peers);
#ifdef __EMSCRIPTEN__
    EM_ASM({
        if (window.__oopNetStart) window.__oopNetStart();
    });
#endif
}

void net_send_shot(Vector3 from, Vector3 to, int weapon)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({
        if (window.__oopSend) window.__oopSend({
            t: "shot", ax: +$0.toFixed(2), ay: +$1.toFixed(2), az: +$2.toFixed(2),
            bx: +$3.toFixed(2), by: +$4.toFixed(2), bz: +$5.toFixed(2), w: $6
        });
    }, from.x, from.y, from.z, to.x, to.y, to.z, weapon);
#else
    (void)from; (void)to; (void)weapon;
#endif
}

void net_send_boom(Vector3 pos, float radius)
{
    if (suppress_net_boom) return;
#ifdef __EMSCRIPTEN__
    EM_ASM({
        if (window.__oopSend) window.__oopSend({
            t: "boom", x: +$0.toFixed(1), y: +$1.toFixed(1), z: +$2.toFixed(1), r: +$3.toFixed(1)
        });
    }, pos.x, pos.y, pos.z, radius);
#else
    (void)pos; (void)radius;
#endif
}

void net_send_event(const char *msg, const char *big)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({
        if (window.__oopSend) window.__oopSend({
            t: "ev", m: UTF8ToString($0), b: UTF8ToString($1)
        });
    }, msg ? msg : "", big ? big : "");
#else
    (void)msg; (void)big;
#endif
}

void net_tick(float dt)
{
    // Interpolate remote peers smoothly and expire stale peers
    for (int i = 0; i < NET_MAX_PEERS; i++) {
        NetPeer *pr = &peers[i];
        if (!pr->active) continue;
        if (game_s - pr->last_rx_s > 6.5f) { pr->active = false; continue; }
        float alpha = Clamp(dt * 14.0f, 0.0f, 1.0f);
        pr->pos = Vector3Lerp(pr->pos, pr->target_pos, alpha);
        pr->yaw = angle_lerp(pr->yaw, pr->target_yaw, alpha);
        pr->anim_t += dt;
        if (pr->in_car) pr->wheel_spin += pr->car_speed * dt / fmaxf(car_models[pr->car_model].wheel_r, 0.25f);
    }

#ifdef __EMSCRIPTEN__
    send_acc += dt;
    if (send_acc >= 0.065f) { // ~15 Hz smooth sync
        send_acc = 0.0f;
        Ped *pl = &peds[PLAYER];
        bool in_car = pl->car >= 0 && pl->car < MAX_CARS && cars[pl->car].used;
        Vector3 pos = in_car ? cars[pl->car].pos : pl->pos;
        float yaw = in_car ? atan2f(car_fwd(&cars[pl->car]).x, car_fwd(&cars[pl->car]).z) : pl->yaw;
        int cm = in_car ? cars[pl->car].model : 0;
        Color cp = in_car ? cars[pl->car].paint : (Color){ 240, 148, 32, 255 };
        float spd = in_car ? car_speed(&cars[pl->car]) : 0.0f;
        float str = in_car ? cars[pl->car].steer : 0.0f;
        int sir = (in_car && cars[pl->car].siren) ? 1 : 0;
        int hrn = (in_car && cars[pl->car].horn) ? 1 : 0;

        char pkt[256];
        snprintf(pkt, sizeof pkt,
                 "{\"t\":\"p\",\"n\":\"%s\",\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"a\":%.3f,\"p\":%.2f,"
                 "\"an\":%d,\"w\":%d,\"ic\":%d,\"cm\":%d,\"r\":%d,\"g\":%d,\"b\":%d,"
                 "\"sp\":%.1f,\"st\":%.2f,\"sr\":%d,\"hr\":%d,\"ht\":%d}",
                 my_net_name, pos.x, pos.y, pos.z, yaw, pl->aim_pitch, pl->anim, pl->weapon,
                 in_car ? 1 : 0, cm, (int)cp.r, (int)cp.g, (int)cp.b, spd, str, sir, hrn, heat);
        EM_ASM({ if (window.__oopSendRaw) window.__oopSendRaw(UTF8ToString($0)); }, pkt);
    }

    // Periodically share authoritative world clock (server picks lowest active client as timekeeper)
    world_sync_acc += dt;
    if (world_sync_acc >= 1.5f) {
        world_sync_acc = 0.0f;
        EM_ASM({
            if (window.__oopSend) window.__oopSend({
                t: "clk", c: +$0.toFixed(2), h: +$1.toFixed(3)
            });
        }, world_get_clock(), day_hours);
    }
#endif
}

void net_draw(int pass)
{
    for (int i = 0; i < NET_MAX_PEERS; i++) {
        NetPeer *pr = &peers[i];
        if (!pr->active) continue;

        if (pr->in_car) {
            CarModel *cm = &car_models[pr->car_model];
            Matrix xf = MatrixMultiply(MatrixRotateY(pr->yaw), MatrixTranslate(pr->pos.x, pr->pos.y, pr->pos.z));
            draw_mesh(cm->body, xf, pr->car_paint, MAT_CAR);
            for (int w = 0; w < 4; w++) {
                Vector3 wp = cm->wheel_pos[w];
                float steer = (w < 2) ? pr->car_steer : 0.0f;
                Matrix wm = MatrixMultiply(MatrixRotateX(pr->wheel_spin), MatrixRotateY(steer));
                wm = MatrixMultiply(wm, MatrixTranslate(wp.x, wp.y, wp.z));
                wm = MatrixMultiply(wm, xf);
                draw_mesh(cm->wheel, wm, WHITE, MAT_PROP);
            }
            if (pass == PASS_MAIN) {
                if (r_night > 0.1f) {
                    Vector3 fwd = { sinf(pr->yaw), 0, cosf(pr->yaw) };
                    light_add(Vector3Add(pr->pos, Vector3Scale(fwd, 5.5f)), (Vector3){ 1.0f, 0.92f, 0.72f }, 12.0f);
                }
                if (pr->siren) {
                    bool flip = ((int)(game_s * 9.0f) & 1) != 0;
                    light_add(Vector3Add(pr->pos, (Vector3){ 0, 2.2f, 0 }),
                              flip ? (Vector3){ 1.6f, 0.15f, 0.15f } : (Vector3){ 0.15f, 0.45f, 1.8f }, 14.0f);
                }
            }
        } else {
            Quaternion rot[MAX_BONES];
            Matrix bones[MAX_BONES];
            Vector3 hips;
            pose_sample(&clips[pr->anim], pr->anim_t, rot, &hips);
            pose_matrices(rot, hips, bones);
            Matrix xf = MatrixMultiply(MatrixRotateY(pr->yaw), MatrixTranslate(pr->pos.x, pr->pos.y, pr->pos.z));
            draw_char(body_mesh[pr->body % BODY_COUNT], xf, bones, pr->pal);
            if (pr->hair >= 0 && pr->hair < HAIR_COUNT)
                draw_char(hair_mesh[pr->hair], xf, bones, pr->pal);
            if (pr->weapon > W_FIST && pr->weapon < W_COUNT && skel.hand_r < skel.count) {
                Matrix gx = MatrixMultiply(bones[skel.hand_r], xf);
                draw_mesh(gun_mesh[pr->weapon], gx, WHITE, MAT_PROP);
            }
        }
    }
}

int net_peers_view(Vector3 *pos_out, int *heat_out, int max)
{
    int n = 0;
    for (int i = 0; i < NET_MAX_PEERS && n < max; i++) {
        if (!peers[i].active) continue;
        pos_out[n] = peers[i].pos;
        if (heat_out) heat_out[n] = peers[i].heat;
        n++;
    }
    return n;
}

void net_draw_hud(int w, int h, float S)
{
    int count = 1;
    for (int i = 0; i < NET_MAX_PEERS; i++) {
        NetPeer *pr = &peers[i];
        if (!pr->active) continue;
        count++;
        Vector3 head = Vector3Add(pr->pos, (Vector3){ 0, pr->in_car ? 2.6f : 2.15f, 0 });
        Vector3 to = Vector3Subtract(head, cam.position);
        Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
        if (Vector3DotProduct(to, fwd) <= 1.0f || Vector3Length(to) > 120.0f) continue;
        Vector2 sc = GetWorldToScreen(head, cam);
        if (sc.x < 0 || sc.x > w || sc.y < 0 || sc.y > h) continue;
        int tw = MeasureText(pr->name, (int)(16 * S));
        DrawRectangle((int)(sc.x - tw * 0.5f - 6), (int)(sc.y - 12 * S), tw + 12, (int)(22 * S), (Color){ 8, 12, 18, 185 });
        DrawText(pr->name, (int)(sc.x - tw * 0.5f), (int)(sc.y - 9 * S), (int)(16 * S), (Color){ 56, 214, 248, 255 });
    }
    // Live synced crew badge top-center
    char pill[48];
    snprintf(pill, sizeof pill, "SYNC %d ONLINE", count);
    int fs = (int)(16 * S);
    int pw = MeasureText(pill, fs);
    DrawRectangle(w / 2 - pw / 2 - 10, (int)(14 * S), pw + 20, (int)(26 * S), (Color){ 8, 12, 18, 175 });
    DrawText(pill, w / 2 - pw / 2, (int)(19 * S), fs, count > 1 ? (Color){ 52, 211, 153, 255 } : (Color){ 251, 191, 36, 255 });
}
