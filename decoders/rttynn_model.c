/* rttynn_model.c — links the RTTY-DEEP model weights into the image.
 *
 * models/rttynn.bin (tools/rtty_nn/export.py). The path is relative to the
 * directory the compiler runs in; the host tests set RTTYNN_MODEL_FILE. */
#ifndef RTTYNN_MODEL_FILE
#define RTTYNN_MODEL_FILE "models/rttynn.bin"
#endif

__asm__(".section .rodata.rttynn_model,\"a\"\n"
        ".balign 8\n"
        ".global rttynn_model_blob\n"
        "rttynn_model_blob:\n"
        ".incbin \"" RTTYNN_MODEL_FILE "\"\n"
        ".global rttynn_model_blob_end\n"
        "rttynn_model_blob_end:\n"
        ".previous\n");
