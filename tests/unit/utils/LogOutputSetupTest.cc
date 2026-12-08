#include <drogon/drogon_test.h>

#include "bootstrap/LogOutputSetup.h"

#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <thread>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace
{
using Clock = std::chrono::steady_clock;

// A pipe-backed stdio stream: what stdout is under Docker and systemd
// (#391). Nothing reaches the read end until the writer flushes, so the test
// can tell "delivered at write time" from "sitting in the buffer".
class PipeStream
{
  public:
    PipeStream()
    {
#ifdef _WIN32
        pipeCreated_ = _pipe(fd_, 64 * 1024, _O_BINARY) == 0;
        ready_ = pipeCreated_;
#else
        pipeCreated_ = ::pipe(fd_) == 0;
        // Non-blocking read end: readAvailable() drains until the pipe is
        // empty instead of blocking on the next line.
        ready_ = pipeCreated_ && (::fcntl(fd_[0], F_SETFL, O_NONBLOCK) == 0);
#endif
        if (ready_)
        {
#ifdef _WIN32
            stream_ = _fdopen(fd_[1], "wb");
#else
            stream_ = ::fdopen(fd_[1], "wb");
#endif
            ready_ = stream_ != nullptr;
        }
    }

    ~PipeStream()
    {
        // Every fd of a created pipe is closed here, whatever went wrong
        // after pipe(): fclose() owns the write end once a stream wraps it.
        if (!pipeCreated_)
            return;
        if (stream_ != nullptr)
            std::fclose(stream_);
        else
            closeEnd(fd_[1]);
        closeEnd(fd_[0]);
    }

    PipeStream(const PipeStream &) = delete;
    PipeStream &operator=(const PipeStream &) = delete;

    bool valid() const
    {
        return ready_;
    }

    std::FILE *stream() const
    {
        return stream_;
    }

    // Reads everything that arrives on the pipe within `within`. Returns true
    // once at least one byte was read, false when the deadline passed first.
    bool readWithin(std::chrono::milliseconds within, std::string &out)
    {
        const auto deadline = Clock::now() + within;
        for (;;)
        {
            readAvailable(out);
            if (!out.empty())
                return true;
            if (Clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

  private:
    static void closeEnd(int fd)
    {
#ifdef _WIN32
        _close(fd);
#else
        ::close(fd);
#endif
    }

    void readAvailable(std::string &out)
    {
#ifdef _WIN32
        DWORD available = 0;
        if (!PeekNamedPipe(
              reinterpret_cast<HANDLE>(_get_osfhandle(fd_[0])),
              nullptr,
              0,
              nullptr,
              &available,
              nullptr
            ))
            return;
        // The pipe is blocking: only ask for bytes that are already in it.
        while (available > 0)
        {
            char buf[4096];
            const unsigned int capacity = static_cast<unsigned int>(sizeof(buf));
            const unsigned int want =
              available < capacity ? static_cast<unsigned int>(available) : capacity;
            const int n = _read(fd_[0], buf, want);
            if (n <= 0)
                return;
            out.append(buf, static_cast<size_t>(n));
            available -= static_cast<DWORD>(n);
        }
#else
        char buf[4096];
        for (;;)
        {
            const ssize_t n = ::read(fd_[0], buf, sizeof(buf));
            if (n <= 0)
                return;
            out.append(buf, static_cast<size_t>(n));
        }
#endif
    }

    bool pipeCreated_ = false;
    bool ready_ = false;
    int fd_[2] = {-1, -1};
    std::FILE *stream_ = nullptr;
};
}  // namespace

// Regression test for #391. In production stdout was a pipe and glibc fully
// buffered it, while trantor's Logger only fflush()es on ERROR/FATAL: INFO and
// WARN lines stayed invisible in `docker logs` until 4 KiB accumulated or an
// ERROR came along. main() applies configureLogStreamBuffering() to stdout for
// that reason; this drives the same function on a pipe-backed stream.
DROGON_TEST(Unit_P1_Logging_PipedStream_DeliversEachLineWithoutErrorLevel)
{
    // Control: with the runtime's default buffering a short line stays in the
    // buffer. If a platform ever flushed by default, the check below would
    // pass without the fix and prove nothing.
    {
        PipeStream unconfigured;
        REQUIRE(unconfigured.valid());
        REQUIRE(std::fputs("INFO  control line\n", unconfigured.stream()) != EOF);
        std::string seen;
        CHECK(!unconfigured.readWithin(std::chrono::milliseconds(150), seen));
    }

    PipeStream configured;
    REQUIRE(configured.valid());
    REQUIRE(bootstrap::configureLogStreamBuffering(configured.stream(), "test stream"));

    // One fwrite() per line and no fflush(): how trantor's Logger writes.
    const std::string line = "INFO  low-volume line\n";
    REQUIRE(std::fwrite(line.data(), 1, line.size(), configured.stream()) == line.size());
    std::string seen;
    REQUIRE(configured.readWithin(std::chrono::milliseconds(2000), seen));
    CHECK(seen.find(line) != std::string::npos);
}
