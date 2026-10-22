// See file_io.h.
#include "file_io.h"
#include "os.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint32_t crc32_bytes(const uint8_t *bytes, size_t length)
{
    // java.util.zip.CRC32's polynomial. Bitwise: the files are kilobytes to a few MB and
    // written off the core thread, so a table would buy nothing measurable here.
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t index = 0; index < length; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void write_be32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 24);
    at[1] = (uint8_t)(value >> 16);
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)value;
}

void write_be64(uint8_t *at, uint64_t value)
{
    write_be32(at, (uint32_t)(value >> 32));
    write_be32(at + 4, (uint32_t)value);
}

uint32_t read_be32(const uint8_t *at)
{
    return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | (uint32_t)at[3];
}

uint64_t read_be64(const uint8_t *at)
{
    return ((uint64_t)read_be32(at) << 32) | read_be32(at + 4);
}

int file_path(char *output, size_t capacity, const char *directory, const char *name)
{
    int written = snprintf(output, capacity, "%s/%s", directory, name);
    return written < 0 || (size_t)written >= capacity ? -1 : 0;
}

uint8_t *file_read_all(const char *path, size_t maximum, size_t *length, int *too_large)
{
    if (too_large)
        *too_large = 0;
    int descriptor = open(path, O_RDONLY | OS_OPEN_FLAGS);
    if (descriptor < 0)
        return NULL;
    struct stat status;
    if (fstat(descriptor, &status) != 0 || status.st_size < 0) {
        close(descriptor);
        return NULL;
    }
    if ((uint64_t)status.st_size > maximum) {
        if (too_large)
            *too_large = 1;
        close(descriptor);
        return NULL;
    }
    size_t size = (size_t)status.st_size;
    uint8_t *bytes = malloc(size + 1);
    if (!bytes) {
        close(descriptor);
        return NULL;
    }
    size_t done = 0;
    while (done < size) {
        ssize_t count = read(descriptor, bytes + done, size - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        done += (size_t)count;
    }
    close(descriptor);
    if (done != size) {
        free(bytes);
        return NULL;
    }
    bytes[size] = 0;
    *length = size;
    return bytes;
}

int file_write_atomically(const char *directory, const char *name, const uint8_t *bytes, size_t length)
{
    char path[4096];
    char temporary[4096];
    if (file_path(path, sizeof path, directory, name) != 0)
        return -1;
    if (snprintf(temporary, sizeof temporary, "%s.tmp", path) >= (int)sizeof temporary)
        return -1;
    int descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | OS_OPEN_FLAGS, 0600);
    if (descriptor < 0)
        return -1;
    size_t done = 0;
    while (done < length) {
        ssize_t count = write(descriptor, bytes + done, length - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        done += (size_t)count;
    }
    int synced = os_sync(descriptor) == 0;
    close(descriptor);
    if (done != length || !synced || os_replace_file(temporary, path) != 0) {
        unlink(temporary);
        return -1;
    }
    // Some filesystems refuse to open or sync a directory; the rename is atomic regardless.
    int directory_descriptor = open(directory, O_RDONLY | OS_OPEN_FLAGS);
    if (directory_descriptor >= 0) {
        os_sync(directory_descriptor);
        close(directory_descriptor);
    }
    return 0;
}

// ---- the writer thread ---------------------------------------------------------------------

struct FileWriterJob {
    FileWriterJob *next;
    char *directory;
    char *name;
    uint8_t *bytes;
    size_t length;
    FileWriterFinish *finish;
    void *opaque;
};

static void *writer_main(void *argument)
{
    FileWriter *writer = argument;
    pthread_mutex_lock(&writer->lock);
    for (;;) {
        while (!writer->head && !writer->stopping)
            pthread_cond_wait(&writer->wake, &writer->lock);
        FileWriterJob *job = writer->head;
        if (!job)
            break;  // stopping, and nothing left
        writer->head = job->next;
        if (!writer->head)
            writer->tail = NULL;
        writer->busy = 1;
        pthread_mutex_unlock(&writer->lock);
        int status = file_write_atomically(job->directory, job->name, job->bytes, job->length);
        if (job->finish)
            job->finish(job->opaque, job->directory, job->name, status);
        free(job->bytes);
        free(job);
        pthread_mutex_lock(&writer->lock);
        writer->busy = 0;
        if (!writer->head)
            pthread_cond_broadcast(&writer->idle);
    }
    pthread_cond_broadcast(&writer->idle);
    pthread_mutex_unlock(&writer->lock);
    return NULL;
}

int file_writer_start(FileWriter *writer)
{
    memset(writer, 0, sizeof *writer);
    pthread_mutex_init(&writer->lock, NULL);
    pthread_cond_init(&writer->wake, NULL);
    pthread_cond_init(&writer->idle, NULL);
    if (pthread_create(&writer->thread, NULL, writer_main, writer) != 0)
        return -1;
    writer->started = 1;
    return 0;
}

void file_writer_stop(FileWriter *writer)
{
    if (!writer->started)
        return;
    pthread_mutex_lock(&writer->lock);
    writer->stopping = 1;
    pthread_cond_signal(&writer->wake);
    pthread_mutex_unlock(&writer->lock);
    pthread_join(writer->thread, NULL);
    pthread_mutex_destroy(&writer->lock);
    pthread_cond_destroy(&writer->wake);
    pthread_cond_destroy(&writer->idle);
    writer->started = 0;
}

int file_writer_queue(FileWriter *writer, const char *directory, const char *name, uint8_t *bytes, size_t length, FileWriterFinish *finish,
                      void *opaque)
{
    size_t directory_length = strlen(directory);
    size_t name_length = strlen(name);
    FileWriterJob *job = malloc(sizeof *job + directory_length + name_length + 2);
    if (!job || !writer->started) {
        free(job);
        free(bytes);
        return -1;
    }
    job->next = NULL;
    job->directory = (char *)(job + 1);
    memcpy(job->directory, directory, directory_length + 1);
    job->name = job->directory + directory_length + 1;
    memcpy(job->name, name, name_length + 1);
    job->bytes = bytes;
    job->length = length;
    job->finish = finish;
    job->opaque = opaque;
    pthread_mutex_lock(&writer->lock);
    if (writer->tail)
        writer->tail->next = job;
    else
        writer->head = job;
    writer->tail = job;
    pthread_cond_signal(&writer->wake);
    pthread_mutex_unlock(&writer->lock);
    return 0;
}

void file_writer_flush(FileWriter *writer)
{
    if (!writer->started)
        return;
    pthread_mutex_lock(&writer->lock);
    while (writer->head || writer->busy)
        pthread_cond_wait(&writer->idle, &writer->lock);
    pthread_mutex_unlock(&writer->lock);
}
