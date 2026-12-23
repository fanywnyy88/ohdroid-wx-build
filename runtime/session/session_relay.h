/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_SESSION_RELAY_H
#define UML_OHOS_SESSION_RELAY_H

#include <pthread.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct uml_session_relay_config {
    int app_fd; /* borrowed socketpair end toward the caller */
    int (*connect_fn)(uint32_t port, uint32_t timeout_ms, int cancel_fd);
    uint32_t port;
    uint32_t timeout_ms;
};

struct uml_session_relay {
    struct uml_session_relay_config config;
    pthread_t thread;
    int started;
};

/* Relays a byte stream. A failed connection closes the stream. The callback
 * returns an owned fd or negative errno and observes shutdown of cancel_fd.
 * Each successful start is paired with stop before releasing session state.
 */
int uml_session_relay_start(struct uml_session_relay *relay, const struct uml_session_relay_config *config);
void uml_session_relay_stop(struct uml_session_relay *relay);

#ifdef __cplusplus
}
#endif
#endif
