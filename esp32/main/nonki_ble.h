#pragma once
#include <stdbool.h>
#include <stddef.h>
bool nonki_ble_start(void);
bool nonki_ble_take(char *text, size_t capacity, int *volume);
void nonki_ble_speaking(void);
void nonki_ble_complete(bool ok);
void nonki_ble_volume_applied(unsigned volume);
