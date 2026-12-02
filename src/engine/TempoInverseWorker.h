// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cw {
// Experimental worker owns the buffers and FFT plan for submitted spectra.
// The audio owner never waits. A missed deadline frees or abandons the slot.
class TempoInverseWorker {
public:
    struct Stats { std::uint64_t offered=0, taken=0, missed=0, full=0; };
    static constexpr unsigned noTicket = unsigned(-1);
    static TempoInverseWorker *prepare(std::size_t samples);
    static Stats stats() noexcept;
    unsigned submit(const std::complex<float> *spectrum) noexcept;
    void cancel(unsigned ticket) noexcept;
private:
    friend class TempoInverseJobs;
    float *borrow(unsigned ticket) noexcept;
    void release(unsigned ticket) noexcept;
    struct Impl;
    explicit TempoInverseWorker(std::size_t samples);
    ~TempoInverseWorker();
    TempoInverseWorker(const TempoInverseWorker &)=delete;
    TempoInverseWorker &operator=(const TempoInverseWorker &)=delete;
    Impl *impl_;
};

class TempoInverseJobs {
public:
    TempoInverseJobs()=default;
    TempoInverseJobs(const TempoInverseJobs &)=delete;
    TempoInverseJobs &operator=(const TempoInverseJobs &)=delete;
    ~TempoInverseJobs() { cancel(); }

    void attach(TempoInverseWorker *worker) noexcept { cancel(); worker_=worker; }
    void submit(unsigned channel,const std::complex<float> *spectrum) noexcept {
        if(worker_ && channel<tickets_.size()) {
            worker_->cancel(tickets_[channel]);
            tickets_[channel]=worker_->submit(spectrum);
        }
    }
    bool pending(unsigned channel) const noexcept {
        return channel<tickets_.size() && tickets_[channel]!=TempoInverseWorker::noTicket;
    }
    template<class Consumer> bool consume(unsigned channel,Consumer &&consumeOutput) {
        if(!pending(channel))return false;
        const auto ticket=std::exchange(tickets_[channel],TempoInverseWorker::noTicket);
        auto *data=worker_->borrow(ticket);
        if(!data)return false;
        struct ReturnSlot {
            TempoInverseWorker &worker;
            unsigned ticket;
            ~ReturnSlot(){worker.release(ticket);}
        } slot{*worker_,ticket};
        std::forward<Consumer>(consumeOutput)(data);
        return true;
    }
    void cancel() noexcept {
        if(worker_)for(auto &ticket:tickets_)
            worker_->cancel(std::exchange(ticket,TempoInverseWorker::noTicket));
    }
private:
    TempoInverseWorker *worker_=nullptr;
    std::array<unsigned,2> tickets_{TempoInverseWorker::noTicket,TempoInverseWorker::noTicket};
};
}
