/* The menu's artwork, drawn in software in the user's colours and saved as PNG files. */
#pragma once

#include <stdint.h>

enum {
    NM_SKIN_DONE,    /* the files are ready */
    NM_SKIN_MORE,    /* call nm_skin_step again */
    NM_SKIN_FAILED,  /* cannot write or out of memory */
    NM_SKIN_CRASHED, /* an earlier run died while drawing this set */
};

typedef struct nm_skin_job {
    char dir[128];
    uint8_t theme[3];
    int opacity;
    int next; /* image to draw next: 00.png, 01.png, ... - see NM_IMG_* in nm_view.h */
} nm_skin_job;

/* Drawing is split up so the plugin keeps running in between: one image per step. */
int nm_skin_begin(nm_skin_job *job, const char *dir, const uint8_t theme[3], int opacity);
int nm_skin_step(nm_skin_job *job);
void nm_skin_cancel(const nm_skin_job *job); /* stopping halfway on purpose */
/* All of it in one go (tests and the PC preview). Returns 0 when the files are ready. */
int nm_skin_ensure(const char *dir, const uint8_t theme[3], int opacity);
/* Changes whenever the artwork does. */
uint32_t nm_skin_id(const uint8_t theme[3], int opacity);
