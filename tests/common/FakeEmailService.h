#pragma once

// tests/common/FakeEmailService.h
//
// P2-5a: a configurable IEmailService fake for notification tests. Install
// it through fulla::drogon::utils::setEmailServiceForTesting() BEFORE the
// request that triggers the send, and reset with nullptr before asserting
// (the factory override is process-wide and is not restored automatically).
//
// Modes:
//   Accept      record, then answer callback(true) inline (Console mode)
//   Fail        record, then answer callback(false) inline (SMTP refused)
//   Throw       throw from sendEmail before recording (transport blew up)
//   AsyncThread record, then answer callback(true) from a detached worker
//               thread -- the real SMTP shape
//
// Records are guarded by a mutex + condition variable because AsyncThread
// answers off the IO loop; waitForCount() is how a test synchronises with a
// fire-and-forget send instead of sleeping a fixed interval.

#include <fulla/drogon/utils/EmailService.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fulla::test::email
{

class FakeEmailService : public fulla::drogon::utils::IEmailService
{
  public:
    enum class Mode
    {
        Accept,
        Fail,
        Throw,
        AsyncThread
    };

    struct Sent
    {
        std::string to;
        std::string subject;
        std::string bodyText;
        std::string bodyHtml;  // empty on the plain-text path
    };

    explicit FakeEmailService(Mode mode = Mode::Accept) : mode_(mode)
    {
    }

    void sendEmail(
      const std::string &to,
      const std::string &subject,
      const std::string &body,
      std::function<void(bool)> &&callback
    ) override
    {
        deliver(to, subject, body, "", std::move(callback));
    }

    void sendEmail(
      const std::string &to,
      const std::string &subject,
      const std::string &bodyText,
      const std::string &bodyHtml,
      std::function<void(bool)> &&callback
    ) override
    {
        deliver(to, subject, bodyText, bodyHtml, std::move(callback));
    }

    /// Snapshot of everything recorded so far (records are not consumed).
    std::vector<Sent> sent() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::vector<Sent>(sent_.begin(), sent_.end());
    }

    /// Addresses of everything recorded so far, in arrival order.
    std::vector<std::string> recipients() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> out;
        for (const auto &s : sent_)
            out.push_back(s.to);
        return out;
    }

    /// Block until at least `count` sends are recorded or `timeout` elapses;
    /// returns the snapshot either way (a short timeout is the idiom for
    /// "nothing else must arrive").
    std::vector<Sent> waitForCount(
      std::size_t count,
      std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)
    ) const
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, timeout, [this, count] { return sent_.size() >= count; });
        return std::vector<Sent>(sent_.begin(), sent_.end());
    }

  private:
    void deliver(
      const std::string &to,
      const std::string &subject,
      const std::string &bodyText,
      const std::string &bodyHtml,
      std::function<void(bool)> &&callback
    )
    {
        if (mode_ == Mode::Throw)
        {
            throw std::runtime_error("fake email transport failure");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            sent_.push_back(Sent{to, subject, bodyText, bodyHtml});
        }
        cv_.notify_all();

        const bool ok = mode_ != Mode::Fail;
        if (mode_ == Mode::AsyncThread)
        {
            // Mirrors SmtpEmailService: the callback is moved into the
            // worker, which answers after sendEmail() has returned.
            auto cb = std::make_shared<std::function<void(bool)>>(std::move(callback));
            std::thread([cb, ok]() {
                if (*cb)
                    (*cb)(ok);
            })
              .detach();
            return;
        }
        if (callback)
            callback(ok);
    }

    Mode mode_;
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    std::deque<Sent> sent_;
};

/// Installs `service` as the process-wide email service for a scope and
/// ALWAYS restores the factory on scope exit -- including the early return a
/// failed REQUIRE takes out of a test.
class ScopedEmailOverride
{
  public:
    explicit ScopedEmailOverride(std::shared_ptr<fulla::drogon::utils::IEmailService> service)
    {
        fulla::drogon::utils::setEmailServiceForTesting(std::move(service));
    }

    ~ScopedEmailOverride()
    {
        fulla::drogon::utils::setEmailServiceForTesting(nullptr);
    }

    ScopedEmailOverride(const ScopedEmailOverride &) = delete;
    ScopedEmailOverride &operator=(const ScopedEmailOverride &) = delete;
};

}  // namespace fulla::test::email
