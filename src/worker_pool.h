// Header-only worker pool that gives each worker thread its own state object.
#ifndef TRACEZL_WORKER_POOL_H_
#define TRACEZL_WORKER_POOL_H_

#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace tracezl {
namespace detail {

template <typename Fn, typename State,
          bool TakesState = std::is_invocable_v<std::decay_t<Fn>&, State&>,
          bool NoState = std::is_invocable_v<std::decay_t<Fn>&>>
struct SubmitTraits {
    static_assert(TakesState || NoState,
                  "Submitted callable must accept WorkerState& or no arguments");
};

template <typename Fn, typename State, bool NoState>
struct SubmitTraits<Fn, State, true, NoState> {
    static constexpr bool takes_state = true;
    using result_type = std::invoke_result_t<std::decay_t<Fn>&, State&>;
};

template <typename Fn, typename State>
struct SubmitTraits<Fn, State, false, true> {
    static constexpr bool takes_state = false;
    using result_type = std::invoke_result_t<std::decay_t<Fn>&>;
};

}  // namespace detail

template <typename WorkerState = std::monostate>
class WorkerPool {
public:
    using StateFactory = std::function<WorkerState()>;

    static std::size_t DefaultWorkerCount() noexcept {
        const unsigned int hardware_threads = std::thread::hardware_concurrency();
        return hardware_threads == 0 ? 1 : static_cast<std::size_t>(hardware_threads);
    }

    template <typename State = WorkerState,
              typename = std::enable_if_t<std::is_default_constructible_v<State>>>
    explicit WorkerPool(std::size_t worker_count = DefaultWorkerCount(),
                        std::size_t max_queue_size = 0)
        : WorkerPool(worker_count, StateFactory([] { return WorkerState{}; }), max_queue_size) {}

    WorkerPool(std::size_t worker_count, StateFactory state_factory, std::size_t max_queue_size = 0)
        : shared_(std::make_shared<SharedState>()) {
        if (worker_count == 0) {
            throw std::invalid_argument("WorkerPool requires at least one worker thread");
        }
        if (!state_factory) {
            throw std::invalid_argument("WorkerPool requires a valid state factory");
        }
        shared_->max_queue_size_ = max_queue_size;

        std::vector<std::unique_ptr<WorkerState>> states;
        states.reserve(worker_count);
        for (std::size_t i = 0; i < worker_count; ++i) {
            states.push_back(std::unique_ptr<WorkerState>(new WorkerState(state_factory())));
        }

        workers_.reserve(worker_count);
        try {
            for (std::size_t i = 0; i < worker_count; ++i) {
                workers_.emplace_back([shared = shared_, state = std::move(states[i])]() mutable {
                    WorkerPool::WorkerLoop(std::move(shared), std::move(state));
                });
                {
                    std::lock_guard<std::mutex> lock(shared_->mutex_);
                    shared_->worker_ids_.insert(workers_.back().get_id());
                }
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(shared_->mutex_);
                shared_->stopping_ = true;
            }
            shared_->cv_.notify_all();
            shared_->not_full_.notify_all();
            for (auto& worker : workers_) {
                if (worker.joinable()) {
                    worker.join();
                }
            }
            throw;
        }
    }

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    WorkerPool(WorkerPool&&) = delete;
    WorkerPool& operator=(WorkerPool&&) = delete;

    ~WorkerPool() {
        std::queue<std::unique_ptr<TaskBase>> pending;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex_);
            shared_->stopping_ = true;
            pending.swap(shared_->tasks_);
        }
        shared_->cv_.notify_all();
        shared_->not_full_.notify_all();

        if (!pending.empty()) {
            auto error = std::make_exception_ptr(std::runtime_error("WorkerPool is stopping"));
            while (!pending.empty()) {
                pending.front()->Fail(error);
                pending.pop();
            }
        }

        const std::thread::id self = std::this_thread::get_id();
        for (auto& worker : workers_) {
            if (!worker.joinable()) {
                continue;
            }
            if (worker.get_id() == self) {
                worker.detach();
            } else {
                worker.join();
            }
        }
    }

    template <typename Fn>
    auto submit(Fn&& fn)
        -> std::future<typename detail::SubmitTraits<Fn, WorkerState>::result_type> {
        using Traits = detail::SubmitTraits<Fn, WorkerState>;
        using Result = typename Traits::result_type;
        using Decayed = std::decay_t<Fn>;

        std::promise<Result> promise;
        std::future<Result> future = promise.get_future();
        auto task = std::make_unique<TaskImpl<Decayed, Result, Traits::takes_state>>(
            std::forward<Fn>(fn), std::move(promise));

        std::exception_ptr rejection;
        bool queued = false;
        {
            std::unique_lock<std::mutex> lock(shared_->mutex_);
            if (shared_->failed_) {
                rejection = shared_->init_error_ ? shared_->init_error_
                                                 : std::make_exception_ptr(std::runtime_error(
                                                       "WorkerPool initialization failed"));
            } else if (shared_->stopping_) {
                rejection = std::make_exception_ptr(std::runtime_error("WorkerPool is stopping"));
            } else {
                if (shared_->max_queue_size_ > 0) {
                    const bool caller_is_worker =
                        shared_->worker_ids_.count(std::this_thread::get_id()) > 0;
                    if (caller_is_worker) {
                        if (shared_->tasks_.size() >= shared_->max_queue_size_) {
                            rejection = std::make_exception_ptr(
                                std::runtime_error("WorkerPool queue is full"));
                        }
                    } else {
                        shared_->not_full_.wait(lock, [this] {
                            return shared_->stopping_ || shared_->failed_ ||
                                   shared_->tasks_.size() < shared_->max_queue_size_;
                        });
                    }
                }

                if (!rejection) {
                    if (shared_->failed_) {
                        rejection = shared_->init_error_
                                        ? shared_->init_error_
                                        : std::make_exception_ptr(std::runtime_error(
                                              "WorkerPool initialization failed"));
                    } else if (shared_->stopping_) {
                        rejection =
                            std::make_exception_ptr(std::runtime_error("WorkerPool is stopping"));
                    } else if (shared_->max_queue_size_ > 0 &&
                               shared_->tasks_.size() >= shared_->max_queue_size_) {
                        rejection =
                            std::make_exception_ptr(std::runtime_error("WorkerPool queue is full"));
                    } else {
                        shared_->tasks_.emplace(std::move(task));
                        queued = true;
                    }
                }
            }
        }

        if (!queued) {
            task->Fail(rejection);
            return future;
        }

        shared_->cv_.notify_one();
        return future;
    }

    std::size_t pending_tasks() const {
        std::lock_guard<std::mutex> lock(shared_->mutex_);
        return shared_->tasks_.size();
    }

private:
    struct TaskBase {
        virtual ~TaskBase() = default;
        virtual void Run(WorkerState& state) noexcept = 0;
        virtual void Fail(std::exception_ptr error) noexcept = 0;
    };

    struct SharedState {
        std::mutex mutex_;
        std::condition_variable cv_;
        std::condition_variable not_full_;
        std::queue<std::unique_ptr<TaskBase>> tasks_;
        std::unordered_set<std::thread::id> worker_ids_;
        std::size_t max_queue_size_ = 0;
        bool stopping_ = false;
        bool failed_ = false;
        std::exception_ptr init_error_;
    };

    template <typename Fn, typename Result, bool TakesState>
    class TaskImpl final : public TaskBase {
    public:
        TaskImpl(Fn fn, std::promise<Result> promise)
            : fn_(std::move(fn)), promise_(std::move(promise)) {}

        void Run(WorkerState& state) noexcept override {
            try {
                if constexpr (std::is_void_v<Result>) {
                    if constexpr (TakesState) {
                        (void)std::invoke(fn_, state);
                    } else {
                        (void)std::invoke(fn_);
                    }
                    promise_.set_value();
                } else {
                    if constexpr (TakesState) {
                        promise_.set_value(std::invoke(fn_, state));
                    } else {
                        promise_.set_value(std::invoke(fn_));
                    }
                }
            } catch (...) {
                Fail(std::current_exception());
            }
        }

        void Fail(std::exception_ptr error) noexcept override {
            try {
                if (!error) {
                    error = std::make_exception_ptr(std::runtime_error("WorkerPool task failed"));
                }
                promise_.set_exception(std::move(error));
            } catch (...) {
                // The promise is already satisfied or has no shared state.
            }
        }

    private:
        Fn fn_;
        std::promise<Result> promise_;
    };

    static void WorkerLoop(std::shared_ptr<SharedState> shared,
                           std::unique_ptr<WorkerState> state) noexcept {
        try {
            for (;;) {
                std::unique_ptr<TaskBase> task;
                bool popped = false;
                {
                    std::unique_lock<std::mutex> lock(shared->mutex_);
                    shared->cv_.wait(lock, [&shared] {
                        return shared->stopping_ || shared->failed_ || !shared->tasks_.empty();
                    });
                    if (shared->stopping_ || shared->failed_) {
                        return;
                    }
                    if (shared->tasks_.empty()) {
                        return;
                    }
                    task = std::move(shared->tasks_.front());
                    shared->tasks_.pop();
                    popped = true;
                }
                if (popped) {
                    shared->not_full_.notify_one();
                }
                task->Run(*state);
            }
        } catch (...) {
            try {
                FailPendingTasks(shared, std::current_exception());
            } catch (...) {
                // Never let an exception escape a worker thread.
            }
        }
    }

    static void FailPendingTasks(const std::shared_ptr<SharedState>& shared,
                                 std::exception_ptr error) {
        std::queue<std::unique_ptr<TaskBase>> pending;
        std::exception_ptr effective_error;
        {
            std::lock_guard<std::mutex> lock(shared->mutex_);
            if (!shared->failed_) {
                shared->failed_ = true;
                shared->init_error_ = error;
            }
            effective_error = shared->init_error_ ? shared->init_error_ : error;
            if (!effective_error) {
                effective_error =
                    std::make_exception_ptr(std::runtime_error("WorkerPool initialization failed"));
            }
            pending.swap(shared->tasks_);
        }
        shared->cv_.notify_all();
        shared->not_full_.notify_all();
        while (!pending.empty()) {
            pending.front()->Fail(effective_error);
            pending.pop();
        }
    }

    std::shared_ptr<SharedState> shared_;
    std::vector<std::thread> workers_;
};

}  // namespace tracezl

#endif  // TRACEZL_WORKER_POOL_H_
