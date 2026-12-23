// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "text_input_wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/vm_sockets.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <xcb-imdkit/encoding.h>
#include <xcb-imdkit/imdkit.h>

struct editor {
    xcb_im_client_t *client;
    xcb_im_input_context_t *context;
    uint32_t generation;
    int automatic;
};

struct stream {
    uint32_t header[UML_TEXT_WORDS];
    char text[UML_TEXT_INPUT_MAX];
    size_t received;
    int subscribed;
    uint32_t sent_generation;
    size_t sent;
    uint32_t focus[UML_TEXT_WORDS];
};

static void change_focus(struct editor *editor, xcb_im_client_t *client,
                         xcb_im_input_context_t *context)
{
    editor->client = client;
    editor->context = context;
    if (++editor->generation == 0)
        ++editor->generation;
}

static void event_callback(xcb_im_t *im, xcb_im_client_t *client,
                           xcb_im_input_context_t *context, const xcb_im_packet_header_fr_t *header,
                           void *frame, void *event, void *data)
{
    struct editor *editor = data;
    switch (header->major_opcode) {
    case XCB_XIM_SET_IC_FOCUS:
        if (context != editor->context)
            change_focus(editor, client, context);
        break;
    case XCB_XIM_RESET_IC:
        if (context && context == editor->context)
            change_focus(editor, client, context);
        break;
    case XCB_XIM_UNSET_IC_FOCUS:
    case XCB_XIM_DESTROY_IC:
        if (context && context == editor->context)
            change_focus(editor, NULL, NULL);
        break;
    case XCB_XIM_CLOSE:
    case XCB_XIM_DISCONNECT:
        if (client == editor->client)
            change_focus(editor, NULL, NULL);
        break;
    case XCB_XIM_FORWARD_EVENT:
        xcb_im_forward_event_full(im, context,
            ((const xcb_im_forward_event_fr_t *)frame)->sequence_number, event);
        break;
    }
}

static int commit(xcb_im_t *im, const struct editor *editor, const char *text, size_t length)
{
    // Reject text that could send an Enter or control sequence to a shell.
    for (size_t i = 0; i < length; ++i) {
        if ((unsigned char)text[i] < 32 || (unsigned char)text[i] == 127)
            return EINVAL;
    }
    size_t encoded_size = 0;
    char *encoded = xcb_utf8_to_compound_text(text, length, &encoded_size);
    if (!encoded || !encoded_size || encoded_size > UINT16_MAX) {
        free(encoded);
        return EILSEQ;
    }
    xcb_im_commit_string(im, editor->context, XCB_XIM_LOOKUP_CHARS,
                         encoded, (uint32_t)encoded_size, 0);
    free(encoded);
    return 0;
}

static void edit_key(xcb_im_t *im, const struct editor *editor, xcb_window_t root,
                     xcb_keycode_t key, unsigned count)
{
    if (!key || !count || count > UML_TEXT_INPUT_MAX_REPEAT)
        return;
    xcb_window_t focus = xcb_im_input_context_get_focus_window(editor->context);
    xcb_key_press_event_t event = {
        .detail = key, .root = root,
        .event = focus ? focus : xcb_im_input_context_get_client_window(editor->context),
        .same_screen = 1,
    };
    for (unsigned i = 0; i < count; ++i) {
        event.response_type = XCB_KEY_PRESS;
        xcb_im_forward_event(im, editor->context, &event);
        event.response_type = XCB_KEY_RELEASE;
        xcb_im_forward_event(im, editor->context, &event);
    }
}

static void resolve_keys(xcb_connection_t *x, xcb_keycode_t keys[3])
{
    const xcb_setup_t *setup = xcb_get_setup(x);
    const unsigned count = setup->max_keycode - setup->min_keycode + 1;
    xcb_get_keyboard_mapping_reply_t *map = xcb_get_keyboard_mapping_reply(x,
        xcb_get_keyboard_mapping(x, setup->min_keycode, count), NULL);
    if (!map)
        return;
    const xcb_keysym_t *symbols = xcb_get_keyboard_mapping_keysyms(map);
    const xcb_keysym_t wanted[] = { 0xff08, 0xffff, 0xff0d }; // BackSpace, Delete, Return
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < sizeof(wanted) / sizeof(wanted[0]); ++j) {
            if (symbols[i * map->keysyms_per_keycode] == wanted[j] && !keys[j])
                keys[j] = setup->min_keycode + i;
        }
    }
    free(map);
}

static int dispatch(int peer, struct stream *request, xcb_im_t *im, const struct editor *editor,
                    xcb_window_t root, const xcb_keycode_t keys[3])
{
    const size_t header_size = sizeof(request->header);
    char *buffer = request->received < header_size ? (char *)request->header : request->text;
    size_t offset = request->received < header_size ? request->received : request->received - header_size;
    size_t size = request->received < header_size ? header_size : ntohl(request->header[UML_TEXT_LENGTH]);
    if (offset < size) {
        ssize_t bytes = recv(peer, buffer + offset, size - offset, 0);
        if (bytes < 0)
            return errno == EAGAIN || errno == EINTR;
        if (bytes == 0)
            return 0;
        request->received += (size_t)bytes;
    }
    if (request->received < header_size)
        return 1;

    const uint32_t op = ntohl(request->header[UML_TEXT_OP]);
    const uint32_t context = ntohl(request->header[UML_TEXT_CONTEXT]);
    const uint32_t length = ntohl(request->header[UML_TEXT_LENGTH]);
    const int valid = request->subscribed
        ? context && ((op == UML_TEXT_COMMIT && length && length <= UML_TEXT_INPUT_MAX) ||
                       (op >= UML_TEXT_BACKSPACE && op <= UML_TEXT_ENTER && length == 1))
        : op == UML_TEXT_SUBSCRIBE && context == 0 && length == 0;
    if (ntohl(request->header[UML_TEXT_MAGIC]) != UML_TEXT_INPUT_MAGIC || !valid)
        return 0;
    if (request->received < header_size + length)
        return 1;

    request->received = 0;
    if (!request->subscribed) {
        request->subscribed = 1;
    } else if (editor->context && editor->generation == context) {
        if (op == UML_TEXT_COMMIT)
            (void)commit(im, editor, request->text, length);
        else
            edit_key(im, editor, root, keys[op - UML_TEXT_BACKSPACE], (unsigned char)request->text[0]);
    }
    return 1;
}

static int publish_focus(int fd, struct stream *stream, const struct editor *editor)
{
    if (!stream->sent) {
        stream->focus[UML_TEXT_MAGIC] = htonl(UML_TEXT_INPUT_MAGIC);
        stream->focus[UML_TEXT_OP] = htonl(editor->context && editor->automatic
            ? UML_TEXT_FOCUS_AUTO : UML_TEXT_FOCUS);
        stream->focus[UML_TEXT_CONTEXT] = htonl(editor->context ? editor->generation : 0);
        stream->sent_generation = editor->generation;
    }
    ssize_t count = send(fd, (char *)stream->focus + stream->sent,
                         sizeof(stream->focus) - stream->sent, MSG_NOSIGNAL);
    if (count < 0) {
        if (errno != EAGAIN && errno != EINTR)
            return 0;
        // A fully blocked first write is still pending.
        if (!stream->sent)
            stream->sent_generation = 0;
        return 1;
    }
    stream->sent += (size_t)count;
    if (stream->sent == sizeof(stream->focus))
        stream->sent = 0;
    return count > 0;
}

static int listen_socket(const struct sockaddr *addr, socklen_t size)
{
    int fd = socket(addr->sa_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    if (bind(fd, addr, size) < 0 || listen(fd, 2) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int listen_for_host(const char *local)
{
    struct sockaddr_vm vm = { .svm_family = AF_VSOCK, .svm_port = UML_TEXT_INPUT_PORT,
                              .svm_cid = VMADDR_CID_ANY };
    struct sockaddr_un unix_addr = { .sun_family = AF_UNIX };
    const struct sockaddr *addr = (const struct sockaddr *)&vm;
    socklen_t size = sizeof(vm);

    // AF_UNIX exposes the same protocol to a local X11 integration test.
    if (local) {
        if (strlen(local) >= sizeof(unix_addr.sun_path))
            return -1;
        strcpy(unix_addr.sun_path, local);
        addr = (const struct sockaddr *)&unix_addr;
        size = sizeof(unix_addr);
    }
    return listen_socket(addr, size);
}

/* An optional, guest-local editor source supplements XIM when an X11 window
 * owns several controls. A byte of 1 announces a newly focused editor and 0
 * clears it. Dropping the stream also clears automatic keyboard eligibility. */
static int read_editor(int fd, struct editor *editor)
{
    unsigned char events[64];
    ssize_t count = recv(fd, events, sizeof(events), 0);
    if (count <= 0)
        return count < 0 && (errno == EAGAIN || errno == EINTR);
    for (ssize_t i = 0; i < count; ++i) {
        if (events[i] > 1)
            return 0;
        if (events[i] || editor->automatic)
            change_focus(editor, editor->client, editor->context);
        editor->automatic = events[i];
    }
    return 1;
}

int main(int argc, char **argv)
{
    const char *local = NULL;
    const char *ready = NULL;
    unsigned long editor_port = 0;
    if (argc == 5 && strcmp(argv[3], "--editor-port") == 0) {
        char *end;
        editor_port = strtoul(argv[4], &end, 10);
        if (*end || !editor_port || editor_port > UINT16_MAX)
            return EXIT_FAILURE;
        argc -= 2;
    }
    if (argc == 3 && strcmp(argv[1], "--ready-file") == 0)
        ready = argv[2];
    else if (argc == 3 && strcmp(argv[1], "--local-socket") == 0)
        local = argv[2];
    else if (argc != 1)
        return EXIT_FAILURE;
    struct editor editor = { .automatic = !editor_port };
    if (getrandom(&editor.generation, sizeof(editor.generation), 0) != sizeof(editor.generation))
        return EXIT_FAILURE;
    if (!editor.generation)
        editor.generation = 1;
    int server = listen_for_host(local);
    if (server < 0) {
        perror("uml-x11-ime listen");
        return EXIT_FAILURE;
    }
    int editor_server = -1;
    if (editor_port) {
        const struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(editor_port),
                                          .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        editor_server = listen_socket((const struct sockaddr *)&addr, sizeof(addr));
        if (editor_server < 0)
            perror("uml-x11-ime editor listen");
    }

    int screen_number;
    xcb_connection_t *x = xcb_connect(NULL, &screen_number);
    if (xcb_connection_has_error(x))
        return EXIT_FAILURE;
    xcb_screen_iterator_t screen = xcb_setup_roots_iterator(xcb_get_setup(x));
    for (int i = 0; i < screen_number; ++i)
        xcb_screen_next(&screen);
    xcb_window_t window = xcb_generate_id(x);
    xcb_keycode_t keys[3] = {0};
    resolve_keys(x, keys);
    xcb_create_window(x, XCB_COPY_FROM_PARENT, window, screen.data->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, NULL);
    uint32_t styles[] = { XCB_IM_PreeditCallbacks | XCB_IM_StatusNothing,
                          XCB_IM_PreeditCallbacks | XCB_IM_StatusCallbacks,
                          XCB_IM_PreeditNothing | XCB_IM_StatusNothing,
                          XCB_IM_PreeditNone | XCB_IM_StatusNone };
    xcb_im_styles_t supported = { sizeof(styles) / sizeof(styles[0]), styles };
    xcb_im_encoding_t encoding = "COMPOUND_TEXT";
    xcb_im_encodings_t encodings = { 1, &encoding };
    xcb_compound_text_init();
    xcb_im_t *im = xcb_im_create(x, screen_number, window, "uml-host", XCB_IM_ALL_LOCALES,
                                 &supported, NULL, NULL, &encodings, 0, event_callback, &editor);
    if (!im || !xcb_im_open_im(im))
        return EXIT_FAILURE;

    xcb_flush(x);
    if (ready) {
        FILE *marker = fopen(ready, "wx");
        if (!marker || fclose(marker) != 0)
            return EXIT_FAILURE;
    }

    enum { X11, HOST_LISTENER, HOST_PEER, EDITOR_LISTENER, EDITOR_PEER };
    struct pollfd fds[] = {
        [X11] = { .fd = xcb_get_file_descriptor(x), .events = POLLIN },
        [HOST_LISTENER] = { .fd = server, .events = POLLIN },
        [HOST_PEER] = { .fd = -1, .events = POLLIN },
        [EDITOR_LISTENER] = { .fd = editor_server, .events = POLLIN },
        [EDITOR_PEER] = { .fd = -1, .events = POLLIN },
    };
    struct stream stream = {0};
    while (!xcb_connection_has_error(x)) {
        xcb_generic_event_t *event;
        while ((event = xcb_poll_for_event(x))) {
            xcb_im_filter_event(im, event);
            free(event);
        }
        xcb_flush(x);
        fds[HOST_PEER].events = POLLIN;
        if (stream.subscribed && (stream.sent || stream.sent_generation != editor.generation))
            fds[HOST_PEER].events |= POLLOUT;
        int events = poll(fds, sizeof(fds) / sizeof(fds[X11]), -1);
        if (events < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        // Resolve X focus changes before handling requests from the host.
        if (fds[X11].revents)
            continue;
        if ((fds[EDITOR_PEER].revents & (POLLHUP | POLLERR | POLLNVAL)) ||
            ((fds[EDITOR_PEER].revents & POLLIN) && !read_editor(fds[EDITOR_PEER].fd, &editor))) {
            close(fds[EDITOR_PEER].fd);
            fds[EDITOR_PEER].fd = -1;
            if (editor.automatic) {
                editor.automatic = 0;
                change_focus(&editor, editor.client, editor.context);
            }
        }
        if (fds[EDITOR_LISTENER].revents & POLLIN) {
            int source = accept4(editor_server, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (source >= 0) {
                if (fds[EDITOR_PEER].fd < 0)
                    fds[EDITOR_PEER].fd = source;
                else
                    close(source);
            }
        }
        if ((fds[HOST_PEER].revents & (POLLHUP | POLLERR | POLLNVAL)) ||
            ((fds[HOST_PEER].revents & POLLIN) &&
                !dispatch(fds[HOST_PEER].fd, &stream, im, &editor, screen.data->root, keys)) ||
            ((fds[HOST_PEER].revents & POLLOUT) && !publish_focus(fds[HOST_PEER].fd, &stream, &editor))) {
            close(fds[HOST_PEER].fd);
            fds[HOST_PEER].fd = -1;
        }
        if (fds[HOST_LISTENER].revents & POLLIN) {
            struct sockaddr_vm addr = {0};
            socklen_t length = sizeof(addr);
            int peer = accept4(server, local ? NULL : (struct sockaddr *)&addr,
                               local ? NULL : &length, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (peer >= 0 && !local && addr.svm_cid != VMADDR_CID_HOST) {
                close(peer);
                continue;
            }
            if (peer >= 0) {
                // A restarted app-side client replaces the previous connection.
                if (fds[HOST_PEER].fd >= 0)
                    close(fds[HOST_PEER].fd);
                fds[HOST_PEER].fd = peer;
                memset(&stream, 0, sizeof(stream));
            }
        }
    }
    if (fds[HOST_PEER].fd >= 0)
        close(fds[HOST_PEER].fd);
    if (fds[EDITOR_PEER].fd >= 0)
        close(fds[EDITOR_PEER].fd);
    if (editor_server >= 0)
        close(editor_server);
    close(server);
    xcb_im_close_im(im);
    xcb_im_destroy(im);
    xcb_disconnect(x);
    if (local)
        unlink(local);
    if (ready)
        unlink(ready);
    return EXIT_SUCCESS;
}
