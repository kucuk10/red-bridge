#include "ir_executor.hpp"

#include "esp_log.h"

namespace rb {
namespace {

constexpr const char* kTag = "ir_exec";
constexpr UBaseType_t kQueueDepth = 8;
constexpr std::uint32_t kStackBytes = 4096;
constexpr UBaseType_t kPriority = 6; // above HAP/httpd so timing between presses stays steady

} // namespace

Result<std::unique_ptr<IrExecutor>> IrExecutor::start(std::unique_ptr<ir::IrTransmitter> transmitter)
{
    std::unique_ptr<IrExecutor> exec(new IrExecutor(std::move(transmitter)));
    exec->queue_ = xQueueCreate(kQueueDepth, sizeof(Job*));
    if (exec->queue_ == nullptr) {
        return fail(ErrorCode::Io, "out of memory for IR queue");
    }
    if (xTaskCreate(&IrExecutor::taskEntry, "ir_exec", kStackBytes, exec.get(), kPriority, &exec->task_) != pdPASS) {
        return fail(ErrorCode::Io, "cannot start IR task");
    }
    return exec;
}

IrExecutor::IrExecutor(std::unique_ptr<ir::IrTransmitter> transmitter) : transmitter_(std::move(transmitter)) {}

IrExecutor::~IrExecutor()
{
    if (task_ != nullptr) {
        vTaskDelete(task_);
    }
    if (queue_ != nullptr) {
        Job* job = nullptr;
        while (xQueueReceive(queue_, &job, 0) == pdTRUE) {
            delete job;
        }
        vQueueDelete(queue_);
    }
}

Result<void> IrExecutor::submit(Job job)
{
    if (job.presses.empty()) {
        return {};
    }
    auto owned = std::make_unique<Job>(std::move(job));
    Job* raw = owned.get();
    if (xQueueSend(queue_, &raw, 0) != pdTRUE) {
        return fail(ErrorCode::Busy, "IR queue is full, try again in a moment");
    }
    owned.release(); // the task deletes it
    return {};
}

void IrExecutor::taskEntry(void* arg)
{
    static_cast<IrExecutor*>(arg)->run();
}

void IrExecutor::run()
{
    for (;;) {
        Job* raw = nullptr;
        if (xQueueReceive(queue_, &raw, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        const std::unique_ptr<Job> job(raw);
        ESP_LOGI(kTag, "%s: sending %u presses", job->label.c_str(), static_cast<unsigned>(job->presses.size()));
        for (const Press& press : job->presses) {
            if (auto r = transmitter_->send(press.signal, job->frameRepeat); !r) {
                ESP_LOGE(kTag, "%s: '%s' failed: %s", job->label.c_str(), press.commandName.c_str(),
                         r.error().message.c_str());
                break; // later presses would land in the wrong menu state
            }
            if (press.waitMs > 0) {
                vTaskDelay(pdMS_TO_TICKS(press.waitMs));
            }
        }
    }
}

} // namespace rb
