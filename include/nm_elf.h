/*
 * ELF Loader tab: finds .elf files on the console and on USB drives, starts them
 * through OnionHEN's own ELF loader (or whatever listens on port 9021) and keeps track of which ones are running.
 */
#pragma once

#include <pthread.h>
#include <stdint.h>

#define NM_ELF_MAX 128

enum { NM_ELF_IDLE, NM_ELF_STARTING, NM_ELF_RUNNING, NM_ELF_FINISHED, NM_ELF_SENT };

typedef struct nm_elf_file {
    char path[256];
    char name[64];
    const char *source; /* "Console", "Autostart", "USB 0" */
    int order;          /* folder number, for sorting */
    long size;
    int pid;
    int state; /* NM_ELF_* */
} nm_elf_file;

typedef struct nm_elf {
    nm_elf_file files[NM_ELF_MAX];
    int count;
    /* one launch at a time, on its own thread: a big file can take a while */
    int busy;
    pthread_t thread;
    pthread_mutex_t lock;
    int job_done; /* under lock, as is everything below */
    int job_pid;  /* > 1: started; 0: sent, no pid known; -1: failed */
    char job_path[256];
    char job_name[64];
    char job_error[128];
} nm_elf;

void nm_elf_init(nm_elf *e);
/* Reads the folders again. Returns 1 when the list or a state changed. */
int nm_elf_scan(nm_elf *e);
/* Starts files[index]. Returns -1 when another launch is still going on. */
int nm_elf_start(nm_elf *e, int index);
/* Ends a running one. Returns 0 on success. */
int nm_elf_stop(nm_elf *e, int index);
/* Returns 1 once when a launch has finished: `ok` and a text for the user. */
int nm_elf_poll(nm_elf *e, int *ok, char *text, int text_size);
void nm_elf_shutdown(nm_elf *e);

/* The host tests point these somewhere else. */
extern const char *nm_elf_root; /* put in front of every folder */
extern int nm_elf_port;         /* OnionHEN's loader; 0 when running without it */
