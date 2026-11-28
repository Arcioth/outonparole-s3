#ifndef NET_H
#define NET_H

#include "game.h"

#define NET_MAX_PEERS 8

typedef struct {
    bool active;
    int id;
    char name[16];
    Vector3 pos, target_pos, vel;
    float yaw, target_yaw, aim_pitch;
    int anim;
    float anim_t;
    int weapon;
    int body, hair;
    Color pal[R_COUNT];
    int in_car;          // 0 = on foot, 1 = driving
    int car_model;
    Color car_paint;
    float car_speed, car_steer, wheel_spin;
    bool siren, horn;
    int heat;
    float last_rx_s;
} NetPeer;

void net_init(void);
void net_tick(float dt);
void net_draw(int pass);
void net_draw_hud(int w, int h, float S);
int  net_peers_view(Vector3 *pos_out, int *heat_out, int max);

// Outbound world sync hooks called from combat.c / jobs.c / missions.c
void net_send_shot(Vector3 from, Vector3 to, int weapon);
void net_send_boom(Vector3 pos, float radius);
void net_send_event(const char *msg, const char *big);

// World clock sync helper implemented in world.c
void world_sync_clock(float clock_sec, float hours);
float world_get_clock(void);

#endif
