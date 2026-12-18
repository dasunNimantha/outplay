#include "media_open.h"

#include <stdio.h>

#include "vfs.h"

#define READ_BUFFER 65536

typedef struct {
    VfsFile *file;
    int64_t position;
} Reader;

static int read_packet(void *opaque, uint8_t *buffer, int size) {
    Reader *reader = opaque;
    int got = vfs_pread(reader->file, buffer, size, reader->position);
    if (got < 0) return AVERROR(EIO);
    if (got == 0) return AVERROR_EOF;
    reader->position += got;
    return got;
}

static int64_t seek(void *opaque, int64_t offset, int whence) {
    Reader *reader = opaque;
    int64_t size = vfs_size(reader->file);
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return size;
    case SEEK_SET: reader->position = offset; break;
    case SEEK_CUR: reader->position += offset; break;
    case SEEK_END: reader->position = size + offset; break;
    default: return AVERROR(EINVAL);
    }
    return reader->position;
}

int media_open(AVFormatContext **format, const char *location, AVDictionary **options) {
    if (!vfs_is_remote(location)) return avformat_open_input(format, location, NULL, options);
    char error[160];
    VfsFile *file = vfs_open(location, error, sizeof error);
    if (!file) {
        av_log(NULL, AV_LOG_WARNING, "%s: %s\n", location, error);
        avformat_free_context(*format);
        *format = NULL;
        return AVERROR(EIO);
    }
    Reader *reader = av_mallocz(sizeof *reader);
    reader->file = file;
    unsigned char *buffer = av_malloc(READ_BUFFER);
    AVIOContext *io = avio_alloc_context(buffer, READ_BUFFER, 0, reader, read_packet, NULL, seek);
    if (!*format) *format = avformat_alloc_context();
    (*format)->pb = io;
    (*format)->flags |= AVFMT_FLAG_CUSTOM_IO;
    int err = avformat_open_input(format, location, NULL, options);
    if (err < 0) { /* the context is freed by FFmpeg, our reader isn't */
        av_freep(&io->buffer);
        avio_context_free(&io);
        vfs_close(file);
        av_free(reader);
    }
    return err;
}

void media_close(AVFormatContext **format) {
    if (!*format) return;
    AVIOContext *io = ((*format)->flags & AVFMT_FLAG_CUSTOM_IO) ? (*format)->pb : NULL;
    avformat_close_input(format);
    if (!io) return;
    Reader *reader = io->opaque;
    av_freep(&io->buffer);
    avio_context_free(&io);
    vfs_close(reader->file);
    av_free(reader);
}
