#include <assert.h>
#include <stdio.h>
#include "../rootdir/usb_boot_policy.h"

int main(void) {
    assert(quark_usb_boot_ready(5, 5, 3600000, 1, 1, 1, "Good", "Charging"));
    assert(quark_usb_boot_ready(100, 5, 4293437, 1, 1, 1, "Good", "Full"));
    assert(!quark_usb_boot_ready(4, 5, 3600000, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(-1, 5, 4000000, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(101, 5, 4000000, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 3599999, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4500001, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 0, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 0, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 1, 0, "Good", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 1, 1, "Overheat", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 1, 1, "Unknown", "Charging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 1, 1, "Good", "Discharging"));
    assert(!quark_usb_boot_ready(50, 5, 4000000, 1, 1, 1, "Good", "Not charging"));
    assert(!quark_usb_boot_ready(19, 20, 4000000, 1, 1, 1, "Good", "Charging"));
    assert(quark_usb_boot_ready(20, 20, 4000000, 1, 1, 1, "Good", "Charging"));
    assert(quark_usb_boot_ready(21, 20, 4000000, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(99, 100, 4293437, 1, 1, 1, "Good", "Full"));
    assert(quark_usb_boot_ready(100, 100, 4293437, 1, 1, 1, "Good", "Full"));
    assert(!quark_usb_boot_ready(20, 20, 3599999, 1, 1, 1, "Good", "Charging"));
    assert(!quark_usb_boot_ready(20, 20, 4000000, 1, 1, 0, "Good", "Charging"));
    assert(quark_usb_boot_parse_capacity("25") == 25);
    assert(quark_usb_boot_parse_capacity("100") == 100);
    assert(quark_usb_boot_parse_capacity("") == 5);
    assert(quark_usb_boot_parse_capacity("4") == 5);
    assert(quark_usb_boot_parse_capacity("101") == 5);
    assert(quark_usb_boot_parse_capacity("20x") == 5);
    assert(quark_usb_boot_parse_capacity("-20") == 5);
    puts("USB boot threshold and battery/USB policy cases passed");
    return 0;
}
