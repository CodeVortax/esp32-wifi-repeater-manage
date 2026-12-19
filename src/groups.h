#pragma once
#include <Arduino.h>

// Device groups are profiles: assigning a device copies the group's daily limit
// and speed caps onto it, and editing the group re-applies them to every member.
// After that the device keeps its own values, so a manual change is never undone
// by an unrelated group edit.
#define GROUPS_MAX 8

struct GroupView {
    uint8_t  id;
    char     name[24];
    uint32_t limitMB;
    uint32_t downKbps;
    uint32_t upKbps;
    uint8_t  members;
};

void groups_init();
int  groups_snapshot(GroupView *out, int maxCount);       // used groups only
int  groups_ofMac(const char *macStr);                    // group id, or -1
bool groups_save(int id, const char *name, uint32_t limitMB, uint32_t downKbps, uint32_t upKbps);
bool groups_remove(int id);
bool groups_assign(const char *macStr, int groupId);      // -1 = leave the group
