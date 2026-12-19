#pragma once

#include "espaudiocore.h"

typedef struct online_stream online_stream_t;

espaudiocore_format_t online_stream_format(const char *path);
online_stream_t *online_stream_open(const char *url, const char *path);
RingbufHandle_t online_stream_buffer(online_stream_t *stream);
bool online_stream_pending(void *stream);
bool online_stream_failed(online_stream_t *stream);
void online_stream_close(online_stream_t *stream);
