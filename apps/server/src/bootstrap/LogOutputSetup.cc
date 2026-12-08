#include "LogOutputSetup.h"

#include <drogon/drogon.h>

namespace bootstrap
{

bool configureLogStreamBuffering(std::FILE *stream, const char *streamName)
{
#ifdef _WIN32
    // The MSVC CRT treats _IOLBF identically to _IOFBF; disabling the buffer
    // makes a piped stream flush on every write.
    constexpr int mode = _IONBF;
#else
    constexpr int mode = _IOLBF;
#endif
    if (std::setvbuf(stream, nullptr, mode, 0) == 0)
        return true;

    LOG_WARN << "setvbuf(" << streamName
             << ") failed; log lines on a piped stream stay fully "
                "buffered until the buffer fills or an ERROR is logged (#391)";
    // The warning went to the stream that is still fully buffered: push it out.
    std::fflush(stdout);
    return false;
}

}  // namespace bootstrap
