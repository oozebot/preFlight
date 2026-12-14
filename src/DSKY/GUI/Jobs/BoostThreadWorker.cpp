///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2021 Tomáš Mészáros @tamasmeszaros
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include <boost/chrono/duration.hpp>
#include <boost/variant/get.hpp>
#include <exception>

#include "BoostThreadWorker.hpp"
#include "luminary/platform/concurrency/Thread.hpp"
#include "DSKY/GUI/Jobs/ProgressIndicator.hpp"
#include "DSKY/GUI/Jobs/ThreadSafeQueue.hpp"

namespace DSKY
{
using namespace Luminary;

void BoostThreadWorker::WorkerMessage::deliver(BoostThreadWorker &runner)
{
    switch (MsgType(get_type()))
    {
    case Empty:
        break;
    case Status:
    {
        auto info = boost::get<StatusInfo>(m_data);
        if (runner.get_pri())
        {
            runner.get_pri()->set_progress(info.status);
            runner.get_pri()->set_status_text(info.msg.c_str());
        }
        break;
    }
    case Finalize:
    {
        auto &entry = boost::get<JobEntry>(m_data);
        entry.job->finalize(entry.canceled, entry.eptr);

        // Unhandled exceptions are rethrown without mercy.
        if (entry.eptr)
            std::rethrow_exception(entry.eptr);

        break;
    }
    case MainThreadCall:
    {
        auto &calldata = boost::get<MainThreadCallData>(m_data);
        calldata.fn();
        calldata.promise.set_value();

        break;
    }
    }
}

void BoostThreadWorker::run()
{
    // The jobs' parallel loops (arrange, emboss) run outside a slice, so their TBB workers are registered as well
    TBBWorkerRegistrar pool_workers;

    bool stop = false;

    while (!stop)
    {
        m_input_queue.consume_one(BlockingWait{0},
                                  [this, &stop](JobEntry &e)
                                  {
                                      if (!e.job)
                                          stop = true;
                                      else
                                      {
                                          m_canceled.store(false);

                                          try
                                          {
                                              e.job->process(*this);
                                          }
                                          catch (...)
                                          {
                                              e.eptr = std::current_exception();
                                          }

                                          e.canceled = m_canceled.load();
                                          m_output_queue.push(std::move(e)); // finalization message
                                      }
                                  });
    };
}

void BoostThreadWorker::update_status(int st, const std::string &msg)
{
    m_output_queue.push(st, msg);
}

std::future<void> BoostThreadWorker::call_on_main_thread(std::function<void()> fn)
{
    MainThreadCallData cbdata{std::move(fn), {}};
    std::future<void> future = cbdata.promise.get_future();

    m_output_queue.push(std::move(cbdata));

    return future;
}

BoostThreadWorker::BoostThreadWorker(std::shared_ptr<ProgressIndicator> pri, boost::thread::attributes &attribs,
                                     const char *name)
    : m_progress(std::move(pri)), m_input_queue{m_running}, m_output_queue{m_running}, m_name{name}
{
    if (m_progress)
        m_progress->set_cancel_callback([this]() { cancel(); });

    // The thread takes the worker's name, with pf_ in front unless the name starts with it already
    const std::string thread_name = m_name.empty()                ? std::string("pf_job")
                                    : m_name.rfind("pf_", 0) == 0 ? m_name
                                                                  : "pf_" + m_name;
    m_thread = create_thread(thread_name.c_str(), attribs, [this] { this->run(); });
}

constexpr int ABORT_WAIT_MAX_MS = 10000;

BoostThreadWorker::~BoostThreadWorker()
{
    bool joined = false;
    try
    {
        cancel_all();
        wait_for_idle(ABORT_WAIT_MAX_MS);
        m_input_queue.push(JobEntry{nullptr});
        joined = join(ABORT_WAIT_MAX_MS);
    }
    catch (...)
    {
    }

    if (!joined)
        BOOST_LOG_TRIVIAL(error) << "Could not join worker thread '" << m_name << "'";
}

bool BoostThreadWorker::join(int timeout_ms)
{
    if (!m_thread.joinable())
        return true;

    if (timeout_ms <= 0)
    {
        m_thread.join();
    }
    else if (m_thread.try_join_for(boost::chrono::milliseconds(timeout_ms)))
    {
        return true;
    }
    else
        return false;

    return true;
}

void BoostThreadWorker::process_events()
{
    while (m_output_queue.consume_one([this](WorkerMessage &msg) { msg.deliver(*this); }))
        ;
}

bool BoostThreadWorker::wait_for_current_job(unsigned timeout_ms)
{
    bool ret = true;

    if (!is_idle())
    {
        bool was_finish = false;
        bool timeout_reached = false;
        while (!timeout_reached && !was_finish)
        {
            timeout_reached = !m_output_queue.consume_one(BlockingWait{timeout_ms},
                                                          [this, &was_finish](WorkerMessage &msg)
                                                          {
                                                              msg.deliver(*this);
                                                              if (msg.get_type() == WorkerMessage::Finalize)
                                                                  was_finish = true;
                                                          });
        }

        ret = !timeout_reached;
    }

    return ret;
}

bool BoostThreadWorker::wait_for_idle(unsigned timeout_ms)
{
    bool timeout_reached = false;
    while (!timeout_reached && !is_idle())
    {
        timeout_reached = !m_output_queue.consume_one(BlockingWait{timeout_ms},
                                                      [this](WorkerMessage &msg) { msg.deliver(*this); });
    }

    return !timeout_reached;
}

bool BoostThreadWorker::push(std::unique_ptr<Job> job)
{
    if (!job)
        return false;

    m_input_queue.push(JobEntry{std::move(job)});
    return true;
}

} // namespace DSKY
