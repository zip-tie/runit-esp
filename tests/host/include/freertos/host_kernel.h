/**
 * @file host_kernel.h
 * @brief Every kernel header, then the calls that the host scheduler (src/host_freertos.c) takes over.
 *
 * ESP-IDF's `freertos/task.h`, `queue.h`, `semphr.h`, `timers.h`, `event_groups.h`, `stream_buffer.h` and
 * `message_buffer.h` all include this file, so code sees the same kernel whichever header it names.
 *
 * The kernel's model (fake-freertos) never runs a task and treats a wait as if its timeout had passed. The host
 * scheduler adds what firmware code needs on top: a created task really runs, and a wait gives the other tasks their
 * turn until what it waits for is there or its timeout has passed. Each call below is renamed to the scheduler's own
 * function, after the kernel's declaration, so the kernel's macros (xSemaphoreTake, ulTaskNotifyTake,
 * xQueueSend, xMessageBufferReceive and the others) reach it too.
 *
 * The scheduler's own source defines HOST_KERNEL_IMPLEMENTATION to call the kernel's functions themselves.
 */
#pragma once

#include "freertos/FreeRTOS.h"

#include <task.h>
#include <queue.h>
#include <semphr.h>
#include <timers.h>
#include <event_groups.h>
#include <stream_buffer.h>
#include <message_buffer.h>

/* ---- ESP-IDF's additions to task.h ------------------------------------------------------------------------------ */

#undef taskENTER_CRITICAL
#undef taskEXIT_CRITICAL
#define taskENTER_CRITICAL(mux)     portENTER_CRITICAL(mux)
#define taskEXIT_CRITICAL(mux)      portEXIT_CRITICAL(mux)
#define taskENTER_CRITICAL_ISR(mux) portENTER_CRITICAL_ISR(mux)
#define taskEXIT_CRITICAL_ISR(mux)  portEXIT_CRITICAL_ISR(mux)

/* ---- the host scheduler's side of the calls (src/host_freertos.c) ----------------------------------------------- */

BaseType_t host_task_create(TaskFunction_t fn, const char* name, configSTACK_DEPTH_TYPE depth, void* arg,
                            UBaseType_t prio, TaskHandle_t* out, BaseType_t core);
TaskHandle_t host_task_create_static(TaskFunction_t fn, const char* name, configSTACK_DEPTH_TYPE depth, void* arg,
                                     UBaseType_t prio, StackType_t* stack, StaticTask_t* tcb, BaseType_t core);
BaseType_t xTaskGetCoreID(TaskHandle_t task);
void host_task_delete(TaskHandle_t task);
void host_task_delay(TickType_t ticks);
BaseType_t host_task_delay_until(TickType_t* previous, TickType_t increment);
uint32_t host_notify_take(UBaseType_t index, BaseType_t clear_on_exit, TickType_t ticks);
BaseType_t host_notify_wait(UBaseType_t index, uint32_t clear_on_entry, uint32_t clear_on_exit, uint32_t* value,
                            TickType_t ticks);
BaseType_t host_queue_send(QueueHandle_t queue, const void* item, TickType_t ticks, BaseType_t position);
BaseType_t host_queue_receive(QueueHandle_t queue, void* buffer, TickType_t ticks);
BaseType_t host_queue_peek(QueueHandle_t queue, void* buffer, TickType_t ticks);
BaseType_t host_semaphore_take(QueueHandle_t semaphore, TickType_t ticks);
BaseType_t host_mutex_take_recursive(QueueHandle_t mutex, TickType_t ticks);
EventBits_t host_event_group_wait(EventGroupHandle_t group, EventBits_t bits, BaseType_t clear_on_exit,
                                  BaseType_t wait_for_all, TickType_t ticks);
size_t host_stream_send(StreamBufferHandle_t stream, const void* data, size_t length, TickType_t ticks);
size_t host_stream_receive(StreamBufferHandle_t stream, void* data, size_t length, TickType_t ticks);

#ifndef HOST_KERNEL_IMPLEMENTATION

#define xTaskCreate(fn, name, depth, arg, prio, out) \
  host_task_create((fn), (name), (depth), (arg), (prio), (out), tskNO_AFFINITY)
#define xTaskCreatePinnedToCore(fn, name, depth, arg, prio, out, core) \
  host_task_create((fn), (name), (depth), (arg), (prio), (out), (core))
#define xTaskCreateStatic(fn, name, depth, arg, prio, stack, tcb) \
  host_task_create_static((fn), (name), (depth), (arg), (prio), (stack), (tcb), tskNO_AFFINITY)
#define xTaskCreateStaticPinnedToCore(fn, name, depth, arg, prio, stack, tcb, core) \
  host_task_create_static((fn), (name), (depth), (arg), (prio), (stack), (tcb), (core))
#define vTaskDelete(task)                         host_task_delete(task)
#define vTaskDelay(ticks)                         host_task_delay(ticks)
#define xTaskDelayUntil(previous, increment)      host_task_delay_until((previous), (increment))
#define ulTaskGenericNotifyTake(index, clear, ticks) host_notify_take((index), (clear), (ticks))
#define xTaskGenericNotifyWait(index, entry, exit, value, ticks) \
  host_notify_wait((index), (entry), (exit), (value), (ticks))
#define xQueueGenericSend(queue, item, ticks, position) host_queue_send((queue), (item), (ticks), (position))
#define xQueueReceive(queue, buffer, ticks)       host_queue_receive((queue), (buffer), (ticks))
#define xQueuePeek(queue, buffer, ticks)          host_queue_peek((queue), (buffer), (ticks))
#define xQueueSemaphoreTake(semaphore, ticks)     host_semaphore_take((semaphore), (ticks))
#define xQueueTakeMutexRecursive(mutex, ticks)    host_mutex_take_recursive((mutex), (ticks))
#define xEventGroupWaitBits(group, bits, clear, all, ticks) \
  host_event_group_wait((group), (bits), (clear), (all), (ticks))
#define xStreamBufferSend(stream, data, length, ticks)    host_stream_send((stream), (data), (length), (ticks))
#define xStreamBufferReceive(stream, data, length, ticks) host_stream_receive((stream), (data), (length), (ticks))

#endif /* HOST_KERNEL_IMPLEMENTATION */
