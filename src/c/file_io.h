// Files the browser core keeps (#67): session.bin, cookies.bin, pages/*.page. Plain POSIX here;
// the Win32 skin will need the same handful of calls (open/write/fsync/rename/readdir/utime).
//
// FileWriter: one process-lifetime thread that does every write, so a navigation or onPause
// never waits on fsync on the core thread (m18 measured the page-store save at 0.6-19.5 ms on
// the path to first paint: PROGRESS.md "#67"). Jobs run in the order queued; a job owns its
// bytes (malloc'd by the caller, freed by the writer). The queue is unbounded on purpose: the
// core queues a session or cookie snapshot only when one changed, and pages one per load.
#ifndef BROWSER_FILE_IO_H
#define BROWSER_FILE_IO_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

uint32_t crc32_bytes(const uint8_t *bytes, size_t length);

// Big-endian fields, as Java's DataOutputStream wrote them (session.bin, *.page).
void write_be32(uint8_t *at, uint32_t value);
void write_be64(uint8_t *at, uint64_t value);
uint32_t read_be32(const uint8_t *at);
uint64_t read_be64(const uint8_t *at);

// The whole file, malloc'd with a NUL after it (callers may treat text as a string). NULL
// when it does not exist, cannot be read, or is larger than maximum (*too_large set then).
uint8_t *file_read_all(const char *path, size_t maximum, size_t *length, int *too_large);

// Temp file, fsync, rename, then fsync of the directory where the system allows it: a crash
// or power cut leaves the old file or the new one, never half of one. 0 on success.
int file_write_atomically(const char *directory, const char *name, const uint8_t *bytes, size_t length);

// "<directory>/<name>" into output (capacity bytes). 0, or -1 when it does not fit.
int file_path(char *output, size_t capacity, const char *directory, const char *name);

typedef struct FileWriterJob FileWriterJob;
// Runs on the writer thread after the job's file was written (status 0) or failed (-1).
typedef void FileWriterFinish(void *opaque, const char *directory, const char *name, int status);

typedef struct FileWriter {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_cond_t idle;
    FileWriterJob *head;
    FileWriterJob *tail;
    int busy;
    int stopping;
    int started;
} FileWriter;

int file_writer_start(FileWriter *writer);
// Writes everything queued, then ends the thread.
void file_writer_stop(FileWriter *writer);
// Takes bytes (malloc'd) in every case. directory and name are copied. finish may be NULL.
int file_writer_queue(FileWriter *writer, const char *directory, const char *name, uint8_t *bytes, size_t length, FileWriterFinish *finish,
                      void *opaque);
// Blocks until every job queued so far has run (tests, and the pause path's "saved" promise).
void file_writer_flush(FileWriter *writer);

#endif
