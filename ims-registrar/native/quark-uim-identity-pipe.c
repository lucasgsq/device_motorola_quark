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


struct uim_result {
    unsigned result, error;
    int sw1, sw2;
    unsigned length;
    unsigned char value[2048];
};

static unsigned u16(const unsigned char *p) {
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

static int query_uim(raw_fn send, void *handle, unsigned id, unsigned char *request,
                     unsigned request_size, struct uim_result *result) {
    unsigned char reply[4096];
    unsigned size = 0;
    int rc = send(handle, id, request, request_size, reply, sizeof(reply), &size, 2800);
    *result = (struct uim_result){.result = 65535, .sw1 = -1, .sw2 = -1};
    if (rc || size > sizeof(reply)) return rc ? rc : -1;
    unsigned offset = 0;
    while (offset + 3 <= size) {
        unsigned tag = reply[offset], length = u16(reply + offset + 1);
        offset += 3;
        if (length > size - offset) return -2;
        const unsigned char *p = reply + offset;
        if (tag == 0x02 && length == 4) {
            result->result = u16(p);
            result->error = u16(p + 2);
        }
        if (tag == 0x10 && id != 0x2f && length == 2) {
            result->sw1 = p[0]; result->sw2 = p[1];
        }
        if ((tag == 0x10 && id == 0x2f) || (tag == 0x11 && id != 0x2f)) {
            if (length > sizeof(result->value)) return -3;
            result->length = length;
            for (unsigned i = 0; i < length; ++i) result->value[i] = p[i];
        }
        offset += length;
    }
    return offset == size ? 0 : -4;
}

struct app_selection {
    unsigned slot, length;
    unsigned char aid[32];
};

static int card_status(raw_fn send, void *handle, struct app_selection *isim) {
    struct uim_result status;
    unsigned char dummy = 0;
    int rc = query_uim(send, handle, 0x2f, &dummy, 0, &status);
    printf("CARD_STATUS transport=%d result=%u error=%u\n",rc,status.result,status.error);
    if (rc || status.result || status.length < 9) return -1;
    const unsigned char *v = status.value;
    unsigned offset = 9;
    unsigned cards = v[8];
    for (unsigned slot = 0; slot < cards; ++slot) {
        if (status.length - offset < 6) return -2;
        unsigned present = v[offset];
        unsigned apps = v[offset + 5];
        printf("slot=%u state=%u upin=%u card_error=%u apps=%u\n",slot + 1,
               present,v[offset + 1],v[offset + 4],apps);
        offset += 6;
        for (unsigned j = 0; j < apps; ++j) {
            if (status.length - offset < 7) return -3;
            const unsigned type = v[offset], state = v[offset + 1], aid_len = v[offset + 6];
            offset += 7;
            if (status.length - offset < aid_len + 7) return -4;
            const unsigned app_flags = offset + aid_len;
            printf("slot=%u app_type=%u app_state=%u aid_len=%u use_upin=%u pin1=%u\n",
                   slot + 1,type,state,aid_len,v[app_flags],v[app_flags + 1]);
            if (present == 1 && type == 5) {
                if (isim->length || (state != 1 && state != 7) || !aid_len ||
                    aid_len > sizeof(isim->aid) || slot >= 2) return -6;
                isim->slot = slot;
                isim->length = aid_len;
                for (unsigned i = 0; i < aid_len; ++i) isim->aid[i] = v[offset + i];
            }
            offset = app_flags + 7;
        }
    }
    return offset == status.length ? 0 : -5;
}

static unsigned ef_request(unsigned char *req, const struct app_selection *sim,
                           unsigned file) {
    unsigned n = 0;
    req[n++] = 0x01; req[n++] = (unsigned char)(2 + sim->length); req[n++] = 0;
    /* Use the ISIM application session, or primary GW provisioning for USIM. */
    req[n++] = sim->length ? (unsigned char)(4 + sim->slot) : 0;
    req[n++] = (unsigned char)sim->length;
    for (unsigned i = 0; i < sim->length; ++i) req[n++] = sim->aid[i];
    req[n++] = 0x02; req[n++] = 7; req[n++] = 0;
    req[n++] = (unsigned char)file; req[n++] = (unsigned char)(file >> 8);
    req[n++] = 4; req[n++] = 0x00; req[n++] = 0x3f;
    req[n++] = 0xff; req[n++] = 0x7f;
    return n;
}

static int read_ef(raw_fn send, void *handle, const struct app_selection *app,
                   unsigned file, unsigned record, struct uim_result *response) {
    unsigned char req[64];
    unsigned n = ef_request(req, app, file);
    req[n++] = 0x03; req[n++] = 4; req[n++] = 0;
    req[n++] = (unsigned char)record; req[n++] = 0; req[n++] = 0; req[n++] = 0;
    return query_uim(send, handle, record ? 0x21 : 0x20, req, n, response);
}

static int identity_field_empty(const struct uim_result *response) {
    if (response->result || response->sw1 != 0x90 || response->sw2 != 0 ||
        response->length < 3) return 0;
    const unsigned size = u16(response->value);
    if (size != response->length - 2) return 0;
    const unsigned char *value = response->value + 2;
    const unsigned offset = size >= 2 && value[0] == 0x80 && value[1] == 0 ? 2 : 0;
    if (offset == size) return 1;
    const unsigned char pad = value[offset];
    if (pad != 0 && pad != 0xff) return 0;
    for (unsigned i = offset + 1; i < size; ++i) {
        if (value[i] != pad) return 0;
    }
    return 1;
}

static int isim_identity_empty(raw_fn send, void *handle, const struct app_selection *isim) {
    struct uim_result response;
    if (read_ef(send, handle, isim, 0x6f02, 0, &response) ||
        !identity_field_empty(&response) ||
        read_ef(send, handle, isim, 0x6f03, 0, &response) ||
        !identity_field_empty(&response)) return 0;

    unsigned char req[64];
    const unsigned n = ef_request(req, isim, 0x6f04);
    if (query_uim(send, handle, 0x24, req, n, &response) ||
        response.result || response.length < 9) return 0;
    const unsigned count = u16(response.value + 7);
    if (!count || count > 255) return 0;
    for (unsigned record = 1; record <= count; ++record) {
        if (read_ef(send, handle, isim, 0x6f04, record, &response) ||
            !identity_field_empty(&response)) return 0;
    }
    return 1;
}

static char digits[16];
static unsigned mnc_digits;

static int read_identity_input(raw_fn send, void *handle, unsigned file, const char *name) {
    const struct app_selection session = {0};
    struct uim_result response;
    const int rc = read_ef(send, handle, &session, file, 0, &response);
    unsigned size = response.length >= 2 ? u16(response.value) : 0;
    if (response.length < 2 || size != response.length - 2) size = 0;
    const unsigned char *value = response.value + 2;
    const unsigned mnc_length = file == 0x6fad && size >= 4 ? value[3] & 15 : 0;
    const int valid = file == 0x6fad ? (mnc_length == 2 || mnc_length == 3)
                                     : (size == 9 && value[0] == 8);
    printf("EF_%s transport=%d result=%u error=%u SW=%02x/%02x bytes=%u format_valid=%d",
           name, rc, response.result, response.error, (unsigned)response.sw1,
           (unsigned)response.sw2, size, valid);
    if (file == 0x6fad) printf(" mnc_digits=%u", mnc_length);
    puts("");
    if (rc || response.result || !valid || response.sw1 != 0x90 || response.sw2 != 0)
        return 1;
    if (file == 0x6fad) {
        mnc_digits = mnc_length;
        return 0;
    }
    const unsigned first = value[1] >> 4;
    if (first > 9 || (value[1] & 15) != 9) return 1;
    digits[0] = (char)('0' + first);
    for (unsigned i = 2; i < 9; ++i) {
        unsigned low = value[i] & 15, high = value[i] >> 4;
        if (low > 9 || high > 9) return 1;
        digits[i * 2 - 3] = (char)('0' + low);
        digits[i * 2 - 2] = (char)('0' + high);
    }
    return 0;
}

static int probe_uim(raw_fn send, void *handle) {
    struct app_selection isim = {0};
    if (card_status(send, handle, &isim)) return 5;
    if (isim.length) {
        if (!isim_identity_empty(send, handle, &isim)) return 5;
        puts("IMS_USIM_FALLBACK_EMPTY_ISIM=1");
    }
    const int imsi = read_identity_input(send, handle, 0x6f07, "IMSI");
    const int ad = read_identity_input(send, handle, 0x6fad, "AD");
    if (imsi || ad) return 6;
    printf("USIM_INPUT %s %u\n", digits, mnc_digits);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "--poll")) {
        puts("Requires --poll: read-only card status and USIM EF_IMSI/EF_AD checks");
        return 2;
    }
    printf("PHASE main pid=%d\n",getpid());
    signal(14, expired);
    alarm(44);
    puts("PHASE loading current QCCI");
    void *cci = dlopen("/vendor/lib/libqmi_cci.so", 2);
    if (!cci) { printf("LOAD CCI %s\n", dlerror()); return 3; }
    puts("PHASE loading current service descriptors");
    void *services = dlopen("/vendor/lib/libqmiservices.so", 2);
    if (!services) { printf("LOAD SERVICES %s\n", dlerror()); dlclose(cci); return 3; }
    list_fn list = (list_fn)dlsym(cci, "qmi_client_get_service_list");
    instance_fn instance = (instance_fn)dlsym(cci, "qmi_client_get_instance_id");
    transport_fn start = (transport_fn)dlsym(cci, "qmi_cci_qmux_xport_register");
    transport_fn stop = (transport_fn)dlsym(cci, "qmi_cci_qmux_xport_unregister");
    stop_ops_fn stop_ops = (stop_ops_fn)dlsym(cci, "qmi_cci_xport_stop");
    void *ipc_ops = dlsym(cci, "qcci_ipc_router_ops");
    object_fn pdc_get = (object_fn)dlsym(services, "uim_get_service_object_internal_v01");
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
    puts("PHASE remove IPC router registration");
    stop_ops(ipc_ops, (void *)0);
    puts("PHASE remove all QMUX registrations");
    for (int port = 0x80; port <= 0xbc; ++port) {
        int rc = stop(port);
        if (rc) { printf("RESET failed port=0x%x rc=%d\n", port, rc); return 3; }
    }
    int port = 0x9d;
    printf("PHASE register single transport 0x%x\n", port);
    int rc = start(port);
    printf("TRANSPORT 0x%x rc=%d\n", port, rc);
    if (rc) return 3;
    service_info entry[1] = {{{0}}}; unsigned capacity=1,total=0;
    rc=list(object,entry,&capacity,&total);
    printf("UIM discovery rc=%d filled=%u total=%u\n",rc,capacity,total);
    if (rc || capacity!=1) { stop(port); return 4; }
    void *handle = (void *)0;
    puts("PHASE open UIM client");
    rc=init(entry,object,indicated,(void *)0,(void *)0,&handle);
    printf("INIT rc=%d\n",rc);
    int result = 4;
    if (!rc && handle) {
        result = probe_uim(send, handle);
        puts("PHASE release client");
        printf("RELEASE rc=%d\n",release(handle));
    }
    puts("PHASE unregister single transport");
    printf("UNREGISTER rc=%d\n", stop(port));
    puts("PHASE closing libraries");
    dlclose(services); dlclose(cci);
    alarm(0);
    return result;
}
