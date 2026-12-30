/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef __linux__
#define _GNU_SOURCE // for the processors this process may use
#endif

#include "team.h"

#include <stddef.h>

#ifdef _WIN32

struct Team* teamNew(unsigned helpers) {
	(void) helpers;
	return NULL;
}

void teamFree(struct Team* t) {
	(void) t;
}

void teamRun(struct Team* t, void (*work)(void* with, unsigned part), void* with, unsigned parts) {
	(void) t;
	for (unsigned i = 0; i < parts; i++) {
		work(with, i);
	}
}

#else

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#endif

enum { TEAM_MOST = 7 };

struct Team {
	pthread_mutex_t lock;
	pthread_cond_t start, done;
	void (*work)(void* with, unsigned part);
	void* with;
	unsigned parts;
	atomic_uint next;  // the first part nobody has taken
	unsigned job;      // counts them, so a helper takes each one once
	unsigned busy;     // the helpers at work on it
	bool open, quit;   // open: helpers may still join in
	unsigned helpers;
	pthread_t threads[TEAM_MOST];
};

static unsigned processors(void) {
#ifdef __linux__
	cpu_set_t set;
	if (!sched_getaffinity(0, sizeof set, &set)) {
		return (unsigned) CPU_COUNT(&set);
	}
#endif
	long const n = sysconf(_SC_NPROCESSORS_ONLN);
	return n > 0 ? (unsigned) n : 1;
}

static void takeParts(struct Team* t, void (*work)(void* with, unsigned part), void* with, unsigned parts) {
	for (unsigned i; (i = atomic_fetch_add(&t->next, 1)) < parts;) {
		work(with, i);
	}
}

static void* helper(void* arg) {
	struct Team* const t = arg;
	unsigned last = 0;
	pthread_mutex_lock(&t->lock);
	while (true) {
		while (!t->quit && (!t->open || t->job == last)) {
			pthread_cond_wait(&t->start, &t->lock);
		}
		if (t->quit) {
			break;
		}
		last = t->job;
		void (*const work)(void*, unsigned) = t->work;
		void* const with = t->with;
		unsigned const parts = t->parts;
		t->busy++;
		pthread_mutex_unlock(&t->lock);
		takeParts(t, work, with, parts);
		pthread_mutex_lock(&t->lock);
		if (!--t->busy) {
			pthread_cond_signal(&t->done);
		}
	}
	pthread_mutex_unlock(&t->lock);
	return NULL;
}

struct Team* teamNew(unsigned helpers) {
	unsigned const spare = processors() - 1;
	helpers = helpers < spare ? helpers : spare;
	helpers = helpers < TEAM_MOST ? helpers : TEAM_MOST;
	struct Team* const t = helpers ? calloc(1, sizeof *t) : NULL;
	if (!t) {
		return NULL;
	}
	pthread_mutex_init(&t->lock, NULL);
	pthread_cond_init(&t->start, NULL);
	pthread_cond_init(&t->done, NULL);
	atomic_init(&t->next, 0);
	// Signals are for the program's own threads
	sigset_t all, before;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &before);
	while (t->helpers < helpers && !pthread_create(&t->threads[t->helpers], NULL, helper, t)) {
		t->helpers++;
	}
	pthread_sigmask(SIG_SETMASK, &before, NULL);
	if (!t->helpers) {
		teamFree(t);
		return NULL;
	}
	return t;
}

void teamFree(struct Team* t) {
	if (!t) {
		return;
	}
	pthread_mutex_lock(&t->lock);
	t->quit = true;
	pthread_cond_broadcast(&t->start);
	pthread_mutex_unlock(&t->lock);
	for (unsigned i = 0; i < t->helpers; i++) {
		pthread_join(t->threads[i], NULL);
	}
	pthread_cond_destroy(&t->done);
	pthread_cond_destroy(&t->start);
	pthread_mutex_destroy(&t->lock);
	free(t);
}

void teamRun(struct Team* t, void (*work)(void* with, unsigned part), void* with, unsigned parts) {
	pthread_mutex_lock(&t->lock);
	t->work = work;
	t->with = with;
	t->parts = parts;
	atomic_store(&t->next, 0);
	t->job++;
	t->open = true;
	pthread_cond_broadcast(&t->start);
	pthread_mutex_unlock(&t->lock);
	takeParts(t, work, with, parts);
	// A helper that's still asleep has nothing left to do, so only those at work are waited for
	pthread_mutex_lock(&t->lock);
	t->open = false;
	while (t->busy) {
		pthread_cond_wait(&t->done, &t->lock);
	}
	pthread_mutex_unlock(&t->lock);
}

#endif
