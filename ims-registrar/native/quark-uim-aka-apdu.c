/* Open a temporary USIM channel and close it on the same QMI client. */
#include <stddef.h>
#include <stdint.h>
extern int dprintf(int, const char *, ...);
extern int strcmp(const char *, const char *);
extern unsigned alarm(unsigned);
extern void (*signal(int, void (*)(int)))(int);
extern void _exit(int);
extern long write(int, const void *, unsigned long);
extern long read(int, void *, unsigned long);
extern int dup(int);
extern int dup2(int, int);
extern int close(int);
extern int getpid(void);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern char *dlerror(void);
extern int dlclose(void *);
/* stdout is reserved for the private response pipe in live mode. */
#define printf(...) dprintf(2, __VA_ARGS__)
#define puts(text) dprintf(2, "%s\n", text)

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
    unsigned result, error, channel;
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
        if (tag == 0x10 && (id == 0x3f || id == 0x42) && length == 1) {
            result->channel = p[0];
        }
        if (tag == 0x10 && id != 0x2f && length == 2) {
            result->sw1 = p[0]; result->sw2 = p[1];
        }
        if ((tag == 0x10 && (id == 0x2f || id == 0x3b)) || (tag == 0x11 && id != 0x2f && id != 0x3b)) {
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

static int card_status(raw_fn send, void *handle, struct app_selection *usim) {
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
            if (present == 1 && type == 2 && state == 7 && !usim->length &&
                aid_len && aid_len <= sizeof(usim->aid) && slot < 2) {
                usim->slot = slot;
                usim->length = aid_len;
                for (unsigned i = 0; i < aid_len; ++i) usim->aid[i] = v[offset + i];
            }
            offset = app_flags + 7;
        }
    }
    return offset == status.length ? 0 : -5;
}

static int probe_uim(raw_fn send, void *handle, const unsigned char *live_input,
                     int response_fd) {
    struct app_selection usim = {0};
    if (card_status(send, handle, &usim) || !usim.length) return 5;

    unsigned char open_request[40] = {0x01, 1, 0, (unsigned char)(usim.slot + 1),
                                      0x10, (unsigned char)(usim.length + 1), 0,
                                      (unsigned char)usim.length};
    for (unsigned i = 0; i < usim.length; ++i) open_request[8 + i] = usim.aid[i];

    struct uim_result opened;
    unsigned message = 0x42;
    int rc = query_uim(send, handle, message, open_request, 8 + usim.length, &opened);
    printf("OPEN message=%#x transport=%d result=%u error=%u channel=%u\n",
           message, rc, opened.result, opened.error, opened.channel);
    if (rc || opened.result || !opened.channel) return 6;

    int auth_rc = -1;
    struct uim_result auth = {0};
    if (opened.channel <= 19) {
        // Octet counts include the two length-prefixed 16-byte fields.
        // A fixed synthetic RAND and an all-zero AUTN make this a negative control.
        const unsigned char cla = opened.channel <= 3 ? opened.channel
                : 0x40 | (opened.channel - 4);
        unsigned char request[52] = {
            0x01, 1, 0, (unsigned char)(usim.slot + 1),
            0x02, 41, 0, 39, 0,
            cla, 0x88, 0, 0x81, 34, 16,
            0x31, 0x7d, 0xd3, 0x66, 0x2e, 0x70, 0xba, 0x29,
            0x41, 0x08, 0xea, 0x36, 0x51, 0x0d, 0xf2, 0x30,
            16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0x10, 1, 0, (unsigned char)opened.channel,
        };
        if (live_input) {
            for (unsigned i = 0; i < 34; ++i) request[14 + i] = live_input[i];
        }
        auth_rc = query_uim(send, handle, 0x3b, request, sizeof(request), &auth);
        printf("AUTH_APDU transport=%d result=%u error=%u response_bytes=%u\n",
               auth_rc, auth.result, auth.error, auth.length);
        if (!auth_rc && auth.length >= 4 && u16(auth.value) == auth.length - 2) {
            unsigned sw1 = auth.value[auth.length - 2], sw2 = auth.value[auth.length - 1];
            if (live_input && (sw1 == 0x61 || sw1 == 0x9f) && auth.length == 4) {
                unsigned char get_response[] = {
                    0x01, 1, 0, (unsigned char)(usim.slot + 1),
                    0x02, 7, 0, 5, 0, cla, 0xc0, 0, 0, (unsigned char)sw2,
                    0x10, 1, 0, (unsigned char)opened.channel,
                };
                auth_rc = query_uim(send, handle, 0x3b, get_response, sizeof(get_response), &auth);
                if (!auth_rc && auth.length >= 4 && u16(auth.value) == auth.length - 2) {
                    sw1 = auth.value[auth.length - 2];
                    sw2 = auth.value[auth.length - 1];
                } else {
                    sw1 = sw2 = 0;
                }
            }
            printf("AUTH_SW=%02x%02x\n", sw1, sw2);
            if (live_input && (auth.result || sw1 != 0x90 || sw2 != 0)) auth_rc = -1;
        }
    }
    unsigned char close_request[] = {0x01, 1, 0, (unsigned char)(usim.slot + 1),
                                     0x11, 1, 0, (unsigned char)opened.channel};
    struct uim_result closed;
    rc = query_uim(send, handle, 0x3f, close_request, sizeof(close_request), &closed);
    printf("CLOSE message=0x3f transport=%d result=%u error=%u\n",
           rc, closed.result, closed.error);
    puts("CARD_STATUS after close");
    if (card_status(send, handle, &usim)) return 8;
    if (rc || closed.result) return 7;
    if (auth_rc) return 9;
    if (!live_input) return 0;
    if (auth.length < 5 || auth.length > 68 || u16(auth.value) != auth.length - 2 ||
            auth.value[auth.length - 2] != 0x90 || auth.value[auth.length - 1] != 0)
        return 9;
    unsigned length = auth.length - 4;
    return write(response_fd, auth.value + 2, length) == length ? 0 : 10;
}

int main(int argc, char **argv) {
    int live = argc == 2 && !strcmp(argv[1], "--live-aka");
    if (argc != 2 || (!live && strcmp(argv[1], "--negative-aka"))) {
        puts("Expected --negative-aka or --live-aka");
        return 2;
    }
    // Keep vendor library diagnostics off the binary response channel.
    int response_fd = -1;
    if (live) {
        response_fd = dup(1);
        if (response_fd < 0) return 10;
        if (dup2(2, 1) < 0) {
            close(response_fd);
            return 10;
        }
    }
    printf("PHASE main pid=%d\n",getpid());
    signal(14, expired);
    alarm(44);
    unsigned char input[34];
    if (live) {
        unsigned done = 0;
        while (done < sizeof(input)) {
            long n = read(0, input + done, sizeof(input) - done);
            if (n <= 0) return 2;
            done += (unsigned)n;
        }
        if (input[0] != 16 || input[17] != 16) return 2;
    }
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
        result = probe_uim(send, handle, live ? input : (void *)0, response_fd);
        puts("PHASE release client");
        printf("RELEASE rc=%d\n",release(handle));
    }
    puts("PHASE unregister single transport");
    printf("UNREGISTER rc=%d\n", stop(port));
    puts("PHASE closing libraries");
    dlclose(services); dlclose(cci);
    alarm(0);
    if (response_fd >= 0) close(response_fd);
    return result;
}
