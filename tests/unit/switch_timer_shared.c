/*
 * FreeSWITCH Modular Media Switching Software Library / Soft-Switch Application
 * Copyright (C) 2026, Anthony Minessale II <anthm@freeswitch.org>
 *
 * Version: MPL 1.1
 *
 * The contents of this file are subject to the Mozilla Public License Version
 * 1.1 (the "License"); you may not use this file except in compliance with
 * the License. You may obtain a copy of the License at
 * http://www.mozilla.org/MPL/
 *
 * Software distributed under the License is distributed on an "AS IS" basis,
 * WITHOUT WARRANTY OF ANY KIND, either express or implied. See the License
 * for the specific language governing rights and limitations under the
 * License.
 *
 * The Original Code is FreeSWITCH Modular Media Switching Software Library / Soft-Switch Application
 *
 * The Initial Developer of the Original Code is
 * Anthony Minessale II <anthm@freeswitch.org>
 * Portions created by the Initial Developer are Copyright (C)
 * the Initial Developer. All Rights Reserved.
 *
 * Contributor(s):
 *
 *
 * switch_timer_shared.c -- soft timer tests on the shared tick (the timer used without timerfd, as on Windows)
 *
 */
#include <switch.h>
#include <test/switch_test.h>

#define INTERVAL_MS 20
#define SAMPLES 160
/* every test needs its thread not to be preempted across a tick, so each gets this many tries */
#define TRIES 5

static switch_timer_t clock_timer;

/* The shared tick, read with a check() that steps nothing. */
static switch_size_t now_tick(void)
{
	switch_core_timer_check(&clock_timer, SWITCH_FALSE);

	return (switch_size_t)clock_timer.tick;
}

/* Waits until the shared tick reaches want; false if it is already past it. */
static switch_bool_t wait_for_tick(switch_size_t want)
{
	switch_size_t t;

	while ((t = now_tick()) < want) {
		switch_sleep(1000);
	}

	return t == want ? SWITCH_TRUE : SWITCH_FALSE;
}

static int module_loaded = 0;

FST_MINCORE_BEGIN("./conf")

FST_SUITE_BEGIN(switch_timer_shared)

FST_SETUP_BEGIN()
{
	if (!module_loaded) {
		const char *err = NULL;

		/* before the soft timer starts, so it runs the shared tick */
		switch_time_set_timerfd(0);
		switch_loadable_module_init(SWITCH_FALSE);
		switch_loadable_module_load_module("", "CORE_SOFTTIMER_MODULE", SWITCH_TRUE, &err);
		module_loaded = 1;
	}

	fst_requires(switch_core_timer_init(&clock_timer, "soft", INTERVAL_MS, SAMPLES, fst_pool) == SWITCH_STATUS_SUCCESS);
}
FST_SETUP_END()

FST_TEARDOWN_BEGIN()
{
	switch_core_timer_destroy(&clock_timer);
}
FST_TEARDOWN_END()

/* A caller that keeps up gets one tick and one frame of samples per next(). */
FST_TEST_BEGIN(test_next_on_time)
{
	int attempt, loops = 25;

	for (attempt = 0; attempt < TRIES; attempt++) {
		switch_timer_t timer = { 0 };
		switch_size_t start, ticks;
		uint32_t first, counted;
		int i;

		fst_requires(switch_core_timer_init(&timer, "soft", INTERVAL_MS, SAMPLES, fst_pool) == SWITCH_STATUS_SUCCESS);
		fst_requires(switch_core_timer_next(&timer) == SWITCH_STATUS_SUCCESS);
		start = now_tick();
		first = timer.samplecount;

		for (i = 0; i < loops; i++) {
			fst_requires(switch_core_timer_next(&timer) == SWITCH_STATUS_SUCCESS);
		}

		ticks = now_tick() - start;
		counted = timer.samplecount - first;
		switch_core_timer_destroy(&timer);

		if (ticks == (switch_size_t)loops && counted == (uint32_t)(loops * SAMPLES)) {
			break;
		}
	}

	fst_check(attempt < TRIES);
}
FST_TEST_END()

/* A next() two or more ticks late returns in the tick it was called in, with the samplecount moved on by the
   ticks missed, as a timerfd read of several expirations does. The one after it waits a tick as usual. */
FST_TEST_BEGIN(test_next_late_returns_at_once)
{
	int late, attempt;

	for (late = 2; late <= 5; late++) {
		for (attempt = 0; attempt < TRIES; attempt++) {
			switch_timer_t timer = { 0 };
			switch_size_t tick, after_late, after_next;
			uint32_t returned, late_count, next_count;
			switch_bool_t on_tick;

			fst_requires(switch_core_timer_init(&timer, "soft", INTERVAL_MS, SAMPLES, fst_pool) == SWITCH_STATUS_SUCCESS);
			fst_requires(switch_core_timer_next(&timer) == SWITCH_STATUS_SUCCESS);
			tick = now_tick();
			returned = timer.samplecount;

			on_tick = wait_for_tick(tick + late);
			fst_requires(switch_core_timer_next(&timer) == SWITCH_STATUS_SUCCESS);
			after_late = now_tick();
			late_count = timer.samplecount;

			fst_requires(switch_core_timer_next(&timer) == SWITCH_STATUS_SUCCESS);
			after_next = now_tick();
			next_count = timer.samplecount;
			switch_core_timer_destroy(&timer);

			if (on_tick && after_late == tick + late && late_count == returned + late * SAMPLES &&
				after_next == tick + late + 1 && next_count == late_count + SAMPLES) {
				break;
			}
		}

		fst_check(attempt < TRIES);
	}
}
FST_TEST_END()

/* The conference member shape: a loop paced by one timer that takes its timestamps from a second one. A pass
   that writes nothing costs the next write one frame of timestamp and no extra tick. */
FST_TEST_BEGIN(test_chain_skipped_write)
{
	int attempt;

	for (attempt = 0; attempt < TRIES; attempt++) {
		switch_timer_t member = { 0 }, wtimer = { 0 };
		switch_size_t last_tick = 0;
		int i, writes = 0, misses = 0, bad = 0;

		fst_requires(switch_core_timer_init(&member, "soft", INTERVAL_MS, SAMPLES, fst_pool) == SWITCH_STATUS_SUCCESS);
		fst_requires(switch_core_timer_init(&wtimer, "soft", INTERVAL_MS, SAMPLES, fst_pool) == SWITCH_STATUS_SUCCESS);

		for (i = 0; i < 20; i++) {
			uint32_t before;

			fst_requires(switch_core_timer_next(&member) == SWITCH_STATUS_SUCCESS);
			misses += i && now_tick() != last_tick + 1;
			last_tick = now_tick();

			if (i == 5 || i == 12) {
				continue;
			}

			before = wtimer.samplecount;
			fst_requires(switch_core_timer_next(&wtimer) == SWITCH_STATUS_SUCCESS);
			misses += now_tick() != last_tick;

			if (writes) {
				bad += wtimer.samplecount != before + ((i == 6 || i == 13) ? 2 : 1) * SAMPLES;
			}
			writes++;
		}

		switch_core_timer_destroy(&member);
		switch_core_timer_destroy(&wtimer);

		if (!misses && !bad) {
			break;
		}
	}

	fst_check(attempt < TRIES);
}
FST_TEST_END()

FST_SUITE_END()

FST_MINCORE_END()
