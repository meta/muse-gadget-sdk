/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* Power off (src/mg_poweroff.c) with the LED tick (src/mg_led.c) and the
 * advertiser as src/mg_ble.c runs it.
 *
 * System OFF: every way into it, the boot's power gate included, waits for
 * the LED's dark frame, so the gadget never sits in System OFF lit.
 *
 * A planned power off (device_action power_off and the battery's shutdown):
 * once the stack frees a dropped link's connection object, recycled() asks
 * mg_ble_start_advertising() for connectable advertising again (fast, in the
 * window the link's loss opened), and only a hold refuses it (the holds of
 * mg_adv_policy.h, which this model and mg_ble.c share). A power off stops
 * advertising before it drops the link, so a central that reconnects when
 * its link drops (an app's retry, Android's autoConnect) finds nothing to
 * connect to between the drop and System OFF, a held key's or the dark
 * frame's wait included; a gadget that stays on (its wake couldn't be armed)
 * advertises again, unless an SMP reset (or the bench reach test) holds
 * advertising until its reboot.
 *
 * The key and its wake are the pin shim's (host_sw0_level; host_sw0_wake_rc
 * for a wake that can't be armed) and the LED tick is the real one; the rest
 * of the app is stand-ins. Each scenario is one boot in a process of its
 * own: System OFF never returns, and mg_poweroff.c's off_pending stays set. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/poweroff.h>

#include "check.h"
#include "host_fakes.h"
#include "mg_adv_policy.h"
#include "mg_app.h"
#include "mg_audio.h"
#include "mg_button.h"
#include "mg_clock.h"
#include "mg_health.h"
#include "mg_led.h"
#include "mg_power.h"
#include "mg_settings.h"
#include "mg_transport.h"
#include "mg_usb.h"

/* The pins (shim/zephyr/drivers/gpio.h): sw0 up, led0 written. */
int host_sw0_level, host_sw0_rc, host_sib_level, host_update_level;
int host_sw0_configures, host_sw0_reads;
struct gpio_callback *host_sw0_callback, *host_sib_callback, *host_update_callback;
int host_led_level, host_led_rc, host_led_writes;
void (*host_led_writing)(int value);

/* ---- the advertiser, as mg_ble.c runs it ---- */

static bool link_up;         /* a central is connected */
static bool adv_on;          /* connectable advertising is running */
static uint8_t adv_holds;    /* what holds it off (mg_adv_policy.h), as mg_ble.c keeps it */
static int seen_disconnects; /* the host_disconnects the stack has taken */

/* Every start of connectable advertising (mg_ble_start_advertising(), from
 * recycled(), the interval's switch or a refresh): none with a link up, none
 * while any hold is in place. */
static void adv_start(void)
{
	if (!link_up && mg_adv_may_start(adv_holds)) {
		adv_on = true;
	}
}

/* The stack takes a disconnect asked for (mg_transport_disconnect(), counted
 * in host_disconnects): the link goes, and recycled() asks for advertising. */
static void stack_runs(void)
{
	if (host_disconnects != seen_disconnects) {
		seen_disconnects = host_disconnects;
		link_up = false;
		adv_start();
	}
}

/* A central connects: legacy advertising ends with the connection. */
static void central_connects(void)
{
	link_up = true;
	adv_on = false;
}

static void adv_hold(enum mg_adv_hold h)
{
	adv_holds = mg_adv_holds_add(adv_holds, h);
	adv_on = false; /* bt_le_adv_stop() */
	mg_transport_disconnect();
}

void mg_ble_hold_for_reset(void)
{
	adv_hold(MG_ADV_HOLD_RESET);
}

void mg_ble_hold_for_power_off(void)
{
	adv_hold(MG_ADV_HOLD_POWER_OFF);
}

void mg_ble_release_power_off_hold(void)
{
	adv_holds = mg_adv_holds_remove(adv_holds, MG_ADV_HOLD_POWER_OFF);
	adv_start(); /* mg_ble_refresh_advertising() */
}

/* ---- the rest of the gadget ---- */

static int poweroffs;            /* sys_poweroff() */
static int led_at_poweroff = -1; /* led0's level then */
static bool dark_at_poweroff;    /* the LED's dark frame had gone out then */
static bool adv_at_off;          /* advertising when System OFF came */
static bool reach_exempt;

int hwinfo_clear_reset_cause(void)
{
	return 0;
}

void sys_poweroff(void)
{
	poweroffs++;
	led_at_poweroff = host_led_level;
	dark_at_poweroff = mg_led_dark_shown();
	adv_at_off = adv_on;
}

/* Stand-ins. */
static uint32_t reset_cause;
static int usb_present; /* 0: on the cell */

uint32_t mg_health_reset_cause(void)
{
	return reset_cause;
}

void mg_health_stop_watchdog(void)
{
}

void mg_health_reach_exempt(bool on)
{
	reach_exempt = on;
}

int mg_usb_present(void)
{
	return usb_present;
}

void mg_usb_arm_wake(bool on_plug)
{
	(void)on_plug;
}

void mg_settings_flush(void)
{
}

void mg_clock_flush(void)
{
}

void mg_audio_stop(void)
{
}

/* No prompt here: the LED tick asks the button about none. */
int mg_button_prompt_ready(enum mg_button_prompt p)
{
	(void)p;
	return 0;
}

int mg_button_prompt_shown(enum mg_button_prompt p, bool ok)
{
	(void)p;
	(void)ok;
	return 0;
}

void mg_button_prompts_hidden(void)
{
}

void mg_button_prompts_resumed(void)
{
}

/* ---- the boot's power gate waits for the dark frame ---- */

/* A dark write that fails until fail_until (the clock), then takes. */
static int64_t fail_until;

static void writing(int value)
{
	(void)value;
	host_led_rc = host_now_ms < fail_until ? -EIO : 0;
}

/* The boot's power gate after a power off on USB, unplugged since (it stays
 * off), with the LED lit at that moment (a device command's light; a bench
 * board's heartbeat frame, a board's cue output). All dark at once: off at
 * once (the tick's next frame, 10 ms). A dark write that fails for a while: off once it took (within the
 * bound). One that never takes: off anyway at the bound (300 ms from the
 * first try), with a log line naming the output left lit. */
static void test_power_gate_dark(void)
{
	static const int fail_ms[] = {0, 150, 1000000};
	const uint8_t on_usb = MG_OFF_ON_USB;

	printf("  power gate: System OFF once the LED's dark frame went out, at most 300 ms on\n");
	for (size_t i = 0; i < ARRAY_SIZE(fail_ms); i++) {
		host_settings_clear();
		CHECK(settings_save_one("mg/off", &on_usb, 1) == 0);
		reset_cause = RESET_LOW_POWER_WAKE; /* woken from that power off */
		usb_present = 0;                    /* by the unplug */
		poweroffs = 0;
		mg_led_init();
		mg_led_resume();
		mg_led_command(MG_LED_COMMAND_ON, 60000);
		host_advance(0);
		CHECK(host_led_level == 1);
		int64_t t0 = host_now_ms;

		fail_until = t0 + fail_ms[i];
		host_led_writing = writing;
		host_log_clear();
		mg_power_boot_gate();
		host_led_writing = NULL;
		CHECK(poweroffs == 1);
		if (i == 0) {
			CHECK(led_at_poweroff == 0 && dark_at_poweroff && host_now_ms - t0 <= 10);
		} else if (i == 1) {
			CHECK(led_at_poweroff == 0 && dark_at_poweroff);
			CHECK(host_now_ms >= fail_until && host_now_ms - t0 < 300);
		} else {
			CHECK(led_at_poweroff == 1 && !dark_at_poweroff && host_now_ms - t0 == 300);
			CHECK(strstr(host_log_buf, "power off: led0 didn't go dark within 300 ms: "
						   "off anyway") != NULL);
		}
		CHECK(i == 2 || strstr(host_log_buf, "didn't go dark") == NULL);
		host_led_rc = 0;
		mg_led_resume();
		mg_led_command(MG_LED_COMMAND_NONE, 0);
		host_advance(0);
	}
}

/* ---- a planned power off: nothing advertises between the drop and System OFF ---- */

/* The boot: the LED tick starts, dark. */
static void booted(void)
{
	mg_led_init();
	host_advance(0);
}

static void test_connected(void)
{
	printf("  power off: nothing advertises between the link's drop and System OFF\n");
	booted();
	central_connects();
	mg_app_power_off("the app asked");
	CHECK(host_disconnects == 1);
	stack_runs();
	CHECK(!link_up);
	CHECK(!adv_on);
	host_advance(300);
	CHECK(poweroffs == 1);
	CHECK(!adv_at_off);
	CHECK(dark_at_poweroff);
}

static void test_no_link(void)
{
	printf("  power off: advertising stops at once with no link up\n");
	booted();
	adv_start(); /* the battery's shutdown, nobody connected */
	CHECK(adv_on);
	mg_app_power_off("battery empty");
	stack_runs();
	CHECK(!adv_on);
	host_advance(300);
	CHECK(poweroffs == 1);
	CHECK(!adv_at_off);
}

static void test_key_held(void)
{
	printf("  power off: nothing advertises while System OFF waits for the key\n");
	booted();
	central_connects();
	host_sw0_level = 1;
	mg_app_power_off("battery empty");
	stack_runs();
	host_advance(300);
	for (int i = 0; i < 10; i++) {
		CHECK(poweroffs == 0);
		CHECK(!adv_on);
		host_advance(100);
	}
	host_sw0_level = 0;
	host_advance(100);
	CHECK(poweroffs == 1);
	CHECK(!adv_at_off);
}

/* A dark frame that takes a while (System OFF waits for it, as at the
 * boot's power gate): still nothing advertises. */
static void test_dark_wait(void)
{
	printf("  power off: nothing advertises while System OFF waits for the dark frame\n");
	booted();
	mg_led_command(MG_LED_COMMAND_ON, 60000);
	host_advance(0);
	central_connects();
	fail_until = host_now_ms + 1000000; /* never takes: off at the bound */
	host_led_writing = writing;
	mg_app_power_off("the app asked");
	stack_runs();
	for (int i = 0; i < 6; i++) {
		host_advance(100);
		CHECK(!adv_on);
	}
	host_led_writing = NULL;
	CHECK(poweroffs == 1);
	CHECK(!adv_at_off);
}

static void test_stays_on(void)
{
	printf("  power off: a gadget whose wake can't be armed stays on and advertises\n");
	booted();
	central_connects();
	host_sw0_wake_rc = -EIO;
	mg_app_power_off("the app asked");
	stack_runs();
	host_advance(300);
	CHECK(poweroffs == 0);
	CHECK(adv_on);
	CHECK(!mg_led_dark_shown());
	CHECK(!reach_exempt);
	/* The phone reconnects and asks again; the wake arms this time. */
	host_sw0_wake_rc = 0;
	central_connects();
	mg_app_power_off("the app asked");
	stack_runs();
	CHECK(!adv_on);
	host_advance(300);
	CHECK(poweroffs == 1);
	CHECK(!adv_at_off);
}

static void test_stays_on_during_reset(void)
{
	printf("  power off: one that stays on during an SMP reset leaves the reset's hold\n");
	booted();
	central_connects();
	mg_ble_hold_for_reset(); /* an SMP reset or the bench reach test: dark until its reboot */
	stack_runs();
	CHECK(!adv_on);
	host_sw0_wake_rc = -EIO;
	mg_app_power_off("battery empty");
	stack_runs();
	host_advance(300);
	CHECK(poweroffs == 0);
	CHECK(!mg_led_dark_shown());
	CHECK(!adv_on); /* the reset's hold stays: nothing to connect to before its reboot */
}

/* ---- one boot per scenario ---- */

int host_checks, host_failures;
static int *boots; /* the scenarios' checks and failures, shared with their processes */

static void boot(void (*scenario)(void))
{
	int st = 0;
	pid_t pid;

	fflush(NULL);
	pid = fork();
	if (pid == 0) {
		host_checks = 0;
		host_failures = 0;
		scenario();
		boots[0] += host_checks;
		boots[1] += host_failures;
		exit(0);
	}
	CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void)
{
	static void (*const scenarios[])(void) = {test_power_gate_dark, test_connected,
						    test_no_link,         test_key_held,
						    test_dark_wait,       test_stays_on,
						    test_stays_on_during_reset};

	boots = mmap(NULL, 2 * sizeof(*boots), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS,
		     -1, 0);
	if (boots == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	for (size_t i = 0; i < ARRAY_SIZE(scenarios); i++) {
		boot(scenarios[i]);
	}
	host_checks += boots[0];
	host_failures += boots[1];
	printf("%d checks, %d failures\n", host_checks, host_failures);
	return host_failures ? 1 : 0;
}
