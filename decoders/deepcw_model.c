/* deepcw_model.c — links the DeepCW narrow model weights into the image.
 *
 * third_party/deepcw/model_en_narrow.bin (tools/deepcw_export.py; model (c) 2026
 * e04, MIT, see third_party/deepcw/LICENSE). The path is relative to the
 * directory the compiler runs in; the host tests set DEEPCW_MODEL_FILE. */
#ifndef DEEPCW_MODEL_FILE
#define DEEPCW_MODEL_FILE "third_party/deepcw/model_en_narrow.bin"
#endif

__asm__(".section .rodata.deepcw_model,\"a\"\n"
        ".balign 8\n"
        ".global deepcw_model_blob\n"
        "deepcw_model_blob:\n"
        ".incbin \"" DEEPCW_MODEL_FILE "\"\n"
        ".global deepcw_model_blob_end\n"
        "deepcw_model_blob_end:\n"
        ".previous\n");
