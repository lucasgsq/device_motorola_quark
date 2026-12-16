/* Read-only status and file checks. AID and file contents are never logged. */
#include <stddef.h>
#include <stdint.h>
extern int printf(const char *, ...);
extern int puts(const char *);
extern int strcmp(const char *, const char *);
extern unsigned alarm(unsigned);
extern void (*signal(int, void (*)(int)))(int);
extern void _exit(int);
extern long write(int, const void *, unsigned long);
extern int getpid(void);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern char *dlerror(void);
extern int dlclose(void *);
extern int fflush(void *);
/* Preserve diagnostics even if a vendor call blocks and the watchdog ends the process. */
#define printf(...) (printf(__VA_ARGS__), fflush((void *)0))
#define puts(text) (puts(text), fflush((void *)0))

typedef struct { unsigned info[5]; } service_info;
_Static_assert(sizeof(service_info) == 20, "QCCI info stride must be 20");
typedef int (*list_fn)(void *, service_info *, unsigned *, unsigned *);
typedef int (*instance_fn)(service_info *, unsigned *);
typedef int (*transport_fn)(int);
typedef void (*stop_ops_fn)(void *, void *);
typedef void *(*object_fn)(int, int, int);

static void expired(int sig) {
    (void)sig;
    const char message[] = "TIMEOUT: discovery incomplete\n";
    (void)write(2, message, sizeof(message)-1);
    _exit(124);
}

typedef void (*ind_cb)(void *, unsigned, void *, unsigned, void *);
typedef int (*init_fn)(service_info *, void *, ind_cb, void *, void *, void **);
typedef int (*raw_fn)(void *, unsigned, void *, unsigned, void *, unsigned, unsigned *, unsigned);
typedef int (*release_fn)(void *);
extern int usleep(unsigned);
static void indicated(void *handle, unsigned id, void *buf, unsigned len, void *cookie) {
    (void)handle; (void)cookie;
    (void)id; (void)buf; (void)len;
}



static unsigned u16(const unsigned char *p) {
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

static int get_device_id(raw_fn send, void *handle, int emit) {
    unsigned char reply[512], empty = 0;
    unsigned size = 0, offset = 0;
    int ok = 0;
    const unsigned char *imei = 0;
    int rc = send(handle, 0x25, &empty, 0, reply, sizeof(reply), &size, 2800);
    if (rc || size > sizeof(reply)) return 5;
    while (offset + 3 <= size) {
        unsigned tag = reply[offset], length = u16(reply + offset + 1);
        offset += 3;
        if (length > size - offset) return 6;
        const unsigned char *value = reply + offset;
        if (tag == 2 && length == 4) ok = !u16(value);
        if (tag == 0x11 && length == 15) imei = value;
        offset += length;
    }
    if (!ok || !imei || offset != size || imei[0] == '0') return 7;
    unsigned sum = 0;
    for (unsigned i = 0; i < 15; ++i) {
        if (imei[i] < '0' || imei[i] > '9') return 8;
        unsigned digit = (imei[i] - '0') * (i % 2 + 1);
        sum += digit > 9 ? digit - 9 : digit;
    }
    if (sum % 10) return 8;
    if (!emit) {
        puts("DMS_DEVICE_ID_AVAILABLE=1");
        return 0;
    }
    if (write(1, imei, 15) != 15 || write(1, "\n", 1) != 1) return 9;
    return 0;
}
int main(int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "--pipe") && strcmp(argv[1], "--check"))) return 2;
    int emit = !strcmp(argv[1], "--pipe");
    signal(14, expired);
    alarm(44);
    void *cci = dlopen("/vendor/lib/libqmi_cci.so", 2);
    if (!cci) return 3;
    void *services = dlopen("/vendor/lib/libqmiservices.so", 2);
    if (!services) { dlclose(cci); return 3; }
    list_fn list = (list_fn)dlsym(cci, "qmi_client_get_service_list");
    instance_fn instance = (instance_fn)dlsym(cci, "qmi_client_get_instance_id");
    transport_fn start = (transport_fn)dlsym(cci, "qmi_cci_qmux_xport_register");
    transport_fn stop = (transport_fn)dlsym(cci, "qmi_cci_qmux_xport_unregister");
    stop_ops_fn stop_ops = (stop_ops_fn)dlsym(cci, "qmi_cci_xport_stop");
    void *ipc_ops = dlsym(cci, "qcci_ipc_router_ops");
    object_fn pdc_get = (object_fn)dlsym(services, "dms_get_service_object_internal_v01");
    init_fn init = (init_fn)dlsym(cci, "qmi_client_init");
    raw_fn send = (raw_fn)dlsym(cci, "qmi_client_send_raw_msg_sync");
    release_fn release = (release_fn)dlsym(cci, "qmi_client_release");
    if (!stop_ops || !ipc_ops || !list || !instance || !start || !stop || !pdc_get || !init || !send || !release) return 3;
    void *object = 0;
    for (int minor = 0; minor < 256 && !object; ++minor)
        object = pdc_get(1, minor, 6);
    if (!object) return 3;
    /* Remove constructor registrations in this process before adding one QMUX path.
       qmi_cci_xport_stop is a vendor ABI, checked against the collected binary. */
    stop_ops(ipc_ops, (void *)0);
    for (int port = 0x80; port <= 0xbc; ++port) {
        int rc = stop(port);
        if (rc) return 3;
    }
    int port = 0x9d;
    int rc = start(port);
    if (rc) return 3;
    service_info entry[1] = {{{0}}}; unsigned capacity=1,total=0;
    rc=list(object,entry,&capacity,&total);
    if (rc || capacity!=1) { stop(port); return 4; }
    void *handle = (void *)0;
    rc=init(entry,object,indicated,(void *)0,(void *)0,&handle);
    int result = 4;
    if (!rc && handle) {
        result = get_device_id(send, handle, emit);
        release(handle);
    }
    stop(port);
    dlclose(services); dlclose(cci);
    alarm(0);
    return result;
}
