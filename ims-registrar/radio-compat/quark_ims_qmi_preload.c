#include "quark_ims_pcscf.h"
#include <stdint.h>

extern void *dlopen(const char *name, int flags);
extern int dlclose(void *handle);
extern void *dlsym(void *handle, const char *name);
extern size_t quark_ims_request_pco(const uint8_t *request, size_t length,
                                   uint8_t *output, size_t capacity);

#ifndef QUARK_QMI_TARGET
#define QUARK_QMI_TARGET "libqmi.so"
#endif

typedef int (*QmiSend)(int, int, unsigned long, unsigned char *, int,
                       unsigned char *, int *, int, int, int *);


extern int quark_wds_transport(int, int);
extern uint64_t quark_wds_session_start(int, const unsigned char *, size_t);
extern void quark_wds_session_stop(int, uint64_t);
extern uint64_t quark_wds_settings_request(int, const unsigned char *,
                                          size_t, unsigned char [7]);
extern void quark_wds_settings_response(int, uint64_t, const unsigned char *, size_t);

enum {
    kWdsService = 1,
    kCreateProfile = 0x27,
    kObservedProfileSize = 32,
    kQmiHeadroom = 64,
    kExtendedProfileSize = 36,
    kQmiInternalError = -1,
};

/* The legacy transport writes headers before the TLV payload. Keep those
 * writes on owned storage even when QDP has supplied an exact-size request. */
int qmi_service_send_msg_sync(int client, int service, unsigned long message,
                              unsigned char *request, int length,
                              unsigned char *reply, int *reply_length,
                              int reply_capacity, int timeout, int *qmi_error) {
    void *library = dlopen(QUARK_QMI_TARGET, 2);
    if (!library) return kQmiInternalError;
    QmiSend send = (QmiSend)dlsym(library, "qmi_service_send_msg_sync");
    if (!send || send == qmi_service_send_msg_sync) {
        dlclose(library);
        return kQmiInternalError;
    }

    int known_transport = quark_wds_transport(client, service);
    uint64_t generation = 0;
    _Alignas(8) unsigned char frame[kQmiHeadroom + kExtendedProfileSize] = {0};
    if (service == kWdsService && message == kCreateProfile &&
        length == kObservedProfileSize) {
        unsigned char *payload = frame + kQmiHeadroom;
        size_t updated = quark_ims_request_pco(request, (size_t)length,
                                               payload, kExtendedProfileSize);
        if (updated) {
            request = payload;
            length = (int)updated;
        }
    }

    if (known_transport && length >= 0) {
        if (message == 0x20)
            generation = quark_wds_session_start(client, request, (size_t)length);
        if (message == 0x21)
            quark_wds_session_stop(client, quark_ims_session_generation(client));
        if (message == 0x2d) {
            unsigned char *payload = frame + kQmiHeadroom;
            generation = quark_wds_settings_request(client, request, (size_t)length, payload);
            if (generation) request = payload;
        }
    }

    int result = send(client, service, message, request, length, reply,
                      reply_length, reply_capacity, timeout, qmi_error);
    if (known_transport && result == 0 && reply && reply_length &&
        *reply_length >= 0 && *reply_length <= reply_capacity) {
        if (message == 0x2d && generation)
            quark_wds_settings_response(client, generation, reply, (size_t)*reply_length);
    }
    if (known_transport && message == 0x20 && result != 0)
        quark_wds_session_stop(client, generation);
    dlclose(library);
    return result;
}



typedef int (*QmiAsync)(int, int, unsigned long, unsigned char *, int,
                        void *, void *, void *, void *);

int qmi_service_send_msg_async(int client, int service, unsigned long message,
                               unsigned char *request, int length,
                               void *service_callback, void *service_data,
                               void *user_callback, void *user_data) {
    void *library = dlopen(QUARK_QMI_TARGET, 2);
    if (!library) return kQmiInternalError;
    QmiAsync send = (QmiAsync)dlsym(library, "qmi_service_send_msg_async");
    if (!send || send == qmi_service_send_msg_async) {
        dlclose(library);
        return kQmiInternalError;
    }
    uint64_t generation = 0;
    if (quark_wds_transport(client, service) && length >= 0) {
        if (message == 0x20)
            generation = quark_wds_session_start(client, request, (size_t)length);
        if (message == 0x21)
            quark_wds_session_stop(client, quark_ims_session_generation(client));
    }
    int result = send(client, service, message, request, length,
                      service_callback, service_data, user_callback, user_data);
    if (result < 0) quark_wds_session_stop(client, generation);
    dlclose(library);
    return result;
}

int qmi_wds_srvc_release_client(int client, int *qmi_error) {
    void *library = dlopen(QUARK_QMI_TARGET, 2);
    if (!library) return kQmiInternalError;
    int (*release)(int, int *) = dlsym(library, "qmi_wds_srvc_release_client");
    if (!release || release == qmi_wds_srvc_release_client) {
        dlclose(library);
        return kQmiInternalError;
    }
    quark_wds_session_stop(client, quark_ims_session_generation(client));
    int result = release(client, qmi_error);
    dlclose(library);
    return result;
}

/* Keep the compatibility library as a direct dependency of the Quark RIL. */
void quark_ims_radio_compat_link(void) {}
