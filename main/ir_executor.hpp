#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "ir/ir_transmitter.hpp"
#include "redbridge/planner.hpp"

namespace rb {

/// Owns the IR emitter and sends queued presses from its own task, so HomeKit and HTTP
/// handlers return immediately even when a menu sequence takes several seconds.
/// Jobs run strictly in submission order, one at a time.
class IrExecutor {
public:
    struct Job {
        std::string label; ///< For logs, e.g. "Living Room Fan: Rotation speed".
        std::vector<Press> presses;
        std::uint8_t frameRepeat = 1;
    };

    [[nodiscard]] static Result<std::unique_ptr<IrExecutor>> start(std::unique_ptr<ir::IrTransmitter> transmitter);
    ~IrExecutor();

    IrExecutor(const IrExecutor&) = delete;
    IrExecutor& operator=(const IrExecutor&) = delete;

    /// Queues a job. Fails with ErrorCode::Busy when the queue is full.
    [[nodiscard]] Result<void> submit(Job job);

private:
    explicit IrExecutor(std::unique_ptr<ir::IrTransmitter> transmitter);
    static void taskEntry(void* arg);
    void run();

    std::unique_ptr<ir::IrTransmitter> transmitter_;
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
};

} // namespace rb
