// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Watches over the board itself: memory, drawing speed and stuck tasks. Restarts it only for
// its own faults, never because a network or a server is away, and always leaves a note.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t restarts;         // by this monitor, over the board's life
    uint32_t crashes;
    uint32_t longest_uptime_h;
    uint32_t own_allocations;  // by our own tasks since start-up; must stay 0
    int32_t  heap_trend;       // change of the hourly low over the hours seen, in bytes
    uint32_t least_stack;      // smallest stack reserve of any of our tasks, in bytes
    int32_t  temperature_c;    // of the chip
    uint32_t hours;            // number of full hours behind heap_trend
} health_status_t;

// Records in logs/log.txt why the last run ended, if it did not end normally. Needs settings.
void health_report_last_run(void);

// Starts the monitor. `drawing` is false if there is no display to watch.
void health_start(bool drawing);

// Called by each of our tasks for itself, when it has finished setting up. Its stack is
// watched, and unless it `may_allocate`, so is the heap: any allocation counts as a fault.
void health_watch_task(bool may_allocate);

health_status_t health_status(void);

// Stores the longest uptime when it has grown. For the main task, because writing to NVS
// allocates memory for a moment, and the monitor itself must not.
void health_save_record(void);

// Lines for the log file, written by the caller because only one task may use it. False if
// there is nothing.
bool health_take_message(char *out, int size);
