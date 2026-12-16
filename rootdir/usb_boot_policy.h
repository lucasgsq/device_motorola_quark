#ifndef QUARK_USB_BOOT_POLICY_H
#define QUARK_USB_BOOT_POLICY_H

#include <stdbool.h>
#include <string.h>

#define QUARK_USB_BOOT_MIN_CAPACITY 5
#define QUARK_USB_BOOT_MAX_CAPACITY 100

/* A missing or invalid threshold retains the historical USB boot minimum. */
static inline int quark_usb_boot_parse_capacity(const char *text) {
    int value = 0;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return QUARK_USB_BOOT_MIN_CAPACITY;
        value = value * 10 + (*text - '0');
        if (value > QUARK_USB_BOOT_MAX_CAPACITY) return QUARK_USB_BOOT_MIN_CAPACITY;
    }
    return value >= QUARK_USB_BOOT_MIN_CAPACITY ? value : QUARK_USB_BOOT_MIN_CAPACITY;
}

/* Percent and microvolts. These are boot gates, not charging limits. */
static inline bool quark_usb_boot_ready(int capacity, int minimum, long voltage,
                                      int present,
                                      int usb_present, int usb_online,
                                      const char *health, const char *status) {
    return minimum >= QUARK_USB_BOOT_MIN_CAPACITY &&
           capacity >= minimum && capacity <= QUARK_USB_BOOT_MAX_CAPACITY &&
           voltage >= 3600000 && voltage <= 4500000 &&
           present == 1 && usb_present == 1 && usb_online == 1 &&
           strcmp(health, "Good") == 0 &&
           (strcmp(status, "Charging") == 0 || strcmp(status, "Full") == 0);
}

#endif
