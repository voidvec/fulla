#pragma once

// Issue #391: stdout buffering for log output. Extracted from main.cc so the
// regression test can drive it on a pipe-backed stream.

#include <cstdio>

namespace bootstrap
{

// Makes `stream` deliver every newline-terminated line as soon as it is
// written, and returns true on success.
//
// Docker and systemd attach stdout to a pipe, which the C runtime fully
// buffers. trantor's Logger only fflush()es on ERROR/FATAL, so INFO and WARN
// lines produced at low volume stay invisible in `docker logs` until the
// buffer fills or an ERROR comes along; in production that looked like logging
// had frozen after the first SMTP send (#391). Line buffering costs one
// write(2) per log line.
//
// Call it before anything is written to `stream`, as the C standard requires
// for setvbuf(). `streamName` only labels the failure message. On failure the
// stream keeps its previous buffering and the warning is flushed explicitly,
// because the buffer it describes is the one holding it.
bool configureLogStreamBuffering(std::FILE *stream, const char *streamName);

}  // namespace bootstrap
