/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_TEXT_INPUT_WIRE_H
#define UML_TEXT_INPUT_WIRE_H

/* A persistent stream of four network-order u32 words and length body bytes.
 * The host subscribes once; the guest sends an initial focus snapshot and
 * subsequent changes. Context zero means no editor. An edit carries the
 * context from a snapshot and applies only while that context is current.
 * COMMIT carries UTF-8 (no NUL). Editing keys carry one repeat-count byte.
 */
#define UML_TEXT_INPUT_PORT 5202
#define UML_TEXT_INPUT_MAGIC 0x55494d32u /* UIM2 */
#define UML_TEXT_INPUT_MAX 4096
#define UML_TEXT_INPUT_MAX_REPEAT 64

enum uml_text_input_word {
    UML_TEXT_MAGIC, UML_TEXT_OP, UML_TEXT_CONTEXT, UML_TEXT_LENGTH, UML_TEXT_WORDS
};

enum uml_text_input_op {
    UML_TEXT_SUBSCRIBE = 1,
    UML_TEXT_FOCUS,
    UML_TEXT_FOCUS_AUTO,
    UML_TEXT_COMMIT,
    UML_TEXT_BACKSPACE,
    UML_TEXT_DELETE,
    UML_TEXT_ENTER,
};

#endif
