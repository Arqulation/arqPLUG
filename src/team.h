/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

// A few threads that share out one piece of work at a time with the thread that has it

struct Team;

// With up to so many helpers, fewer where there aren't the processors for them. NULL for none at all, also where
// the system has no POSIX threads
struct Team* teamNew(unsigned helpers);
void teamFree(struct Team* t);

// Does parts 0 to parts - 1, each once, in any order and on any of the threads, and returns when all are done
void teamRun(struct Team* t, void (*work)(void* with, unsigned part), void* with, unsigned parts);
