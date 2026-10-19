// Timers on a fake clock: order, intervals, clearing, arguments, the per-callback budget,
// and cancellation by navigation and by closing the tab.
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static JsProcess *process;
static int64_t fake_now;

static int64_t fake_clock(void *opaque)
{
    (void)opaque;
    return fake_now;
}

static void run(JsTab *tab, const char *source)
{
    int threw;
    char *text = evaluate(tab, source, &threw);
    if (threw)
        printf("  (setup threw: %s)\n", text);
    free(text);
}

static void expect_console(JsTab *tab, const char *expected, const char *name)
{
    char *console = take_console(tab);
    check(strcmp(console, expected) == 0, name, console);
    free(console);
}

static void test_order_and_delay(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 1000;
    run(tab, "setTimeout(function () { console.log('b 20'); }, 20);"
             "setTimeout(function () { console.log('a 10'); }, 10);"
             "setTimeout(function () { console.log('c 10 later id'); }, 10);"
             "setTimeout(function () { console.log('zero'); });");
    check(js_tab_run_timers(tab) == 10, "zero_runs_and_next_in_10", NULL);
    expect_console(tab, "zero\n", "zero_delay_first");
    fake_now = 1009;
    check(js_tab_run_timers(tab) == 1, "nothing_due_at_9", NULL);
    expect_console(tab, "", "not_early");
    fake_now = 1025;
    check(js_tab_run_timers(tab) == -1, "all_ran_none_left", NULL);
    expect_console(tab, "a 10\nc 10 later id\nb 20\n", "due_order_then_id_order");
    js_tab_destroy(tab);
}

static void test_nested_zero_timeout_waits(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 0;
    run(tab, "var n = 0; function again() { n++; console.log('tick ' + n); setTimeout(again, 0); } setTimeout(again, 0);");
    check(js_tab_run_timers(tab) == 0, "rescheduled_zero_is_due_now", NULL);
    expect_console(tab, "tick 1\n", "one_tick_per_run");
    js_tab_run_timers(tab);
    expect_console(tab, "tick 2\n", "next_tick_next_run");
    js_tab_destroy(tab);
}

static void test_intervals_and_clearing(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 0;
    run(tab, "var count = 0; var id = setInterval(function (label) { count++; console.log(label + count); if (count === 3) clearInterval(id); }, 100, 'i');"
             "var cancelled = setTimeout(function () { console.log('cancelled ran'); }, 50); clearTimeout(cancelled);"
             "clearTimeout(12345); clearTimeout('junk');");
    for (int step = 1; step <= 5; step++) {
        fake_now = step * 100;
        js_tab_run_timers(tab);
    }
    expect_console(tab, "i1\ni2\ni3\n", "interval_three_then_self_cleared");
    check(js_tab_run_timers(tab) == -1, "interval_gone", NULL);
    run(tab, "var fast = 0; var f = setInterval(function () { fast++; }, 0);");
    fake_now += 3;
    js_tab_run_timers(tab);
    check(evaluates_to(tab, "fast", "0"), "interval_zero_clamped_to_4ms", NULL);
    fake_now += 1;
    js_tab_run_timers(tab);
    check(evaluates_to(tab, "clearInterval(f); fast", "1"), "interval_clamped_runs_at_4ms", NULL);
    check(evaluates_to(tab, "typeof setTimeout(function(){}, 1)", "number"), "returns_id", NULL);
    check(throws_with(tab, "setTimeout('console.log(1)', 0)", "string callbacks are not supported"), "string_callback_refused", NULL);
    check(evaluates_to(tab, "setTimeout(function(){}, NaN) > 0 && setTimeout(function(){}, -5) > 0", "true"), "bad_delays_are_zero", NULL);
    js_tab_destroy(tab);
}

// A timer callback is a task like any other: real work in one (React's first render in
// NewsSite-Next, a benchmark step on a slow phone) takes hundreds of ms and must finish.
// Only a runaway is stopped, at the same 5 s budget an evaluation has.
static void test_long_task_completes(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 0;
    run(tab, "setTimeout(function () { var end = Date.now() + 300; while (Date.now() < end) {} console.log('long task done'); }, 0);");
    js_tab_run_timers(tab);
    char *console = take_console(tab);
    check(strstr(console, "long task done") != NULL && strstr(console, "was stopped") == NULL, "long_timer_task_completes", console);
    free(console);
    js_tab_destroy(tab);
}

static void test_errors_and_budget(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 0;
    // The stopping mechanism, with a short budget so the test is quick.
    js_process_set_timer_budget_ms(process, 50);
    run(tab, "setTimeout(function () { throw new Error('timer boom'); }, 0);"
             "setTimeout(function () { console.log('still runs'); }, 0);");
    js_tab_run_timers(tab);
    char *console = take_console(tab);
    check(strstr(console, "Uncaught Error: timer boom") && strstr(console, "still runs"), "throwing_timer_reported_others_run", console);
    free(console);

    run(tab, "setTimeout(function () { while (true) {} }, 0); setTimeout(function () { console.log('after the spin'); }, 0);");
    int64_t started = js_monotonic_ms();
    js_tab_run_timers(tab);
    int64_t elapsed = js_monotonic_ms() - started;
    console = take_console(tab);
    check(strstr(console, "ran past the 50 ms timer budget and was stopped") != NULL, "spinning_timeout_stopped_and_reported", console);
    check(strstr(console, "after the spin") != NULL, "next_timer_still_runs", console);
    free(console);
    char detail[64];
    snprintf(detail, sizeof detail, "%lld ms", (long long)elapsed);
    check(elapsed >= 45 && elapsed < 1000, "stopped_near_50ms", detail);

    run(tab, "var spins = 0; setInterval(function () { spins++; while (true) {} }, 10);");
    fake_now = 10;
    js_tab_run_timers(tab);
    console = take_console(tab);
    check(strstr(console, "interval cleared") != NULL, "spinning_interval_cleared", console);
    free(console);
    fake_now = 1000;
    check(js_tab_run_timers(tab) == -1 && evaluates_to(tab, "spins", "1"), "spinning_interval_not_rerun", NULL);

    // A catch inside the callback must not swallow the budget: the interrupt is uncatchable.
    run(tab, "setTimeout(function () { try { while (true) {} } catch (e) { console.log('caught?!'); } }, 0);");
    js_tab_run_timers(tab);
    console = take_console(tab);
    check(strstr(console, "caught?!") == NULL && strstr(console, "was stopped"), "budget_uncatchable", console);
    free(console);

    // The 5 s evaluation budget is unchanged by the timer budget (shortened here for speed).
    js_process_set_time_budget_ms(process, 200);
    started = js_monotonic_ms();
    check(throws_with(tab, "while (true) {}", "interrupted"), "evaluation_budget_still_applies", NULL);
    elapsed = js_monotonic_ms() - started;
    snprintf(detail, sizeof detail, "%lld ms", (long long)elapsed);
    check(elapsed >= 190 && elapsed < 2000, "evaluation_budget_is_its_own", detail);
    js_process_set_time_budget_ms(process, 5000);
    js_process_set_timer_budget_ms(process, 5000);
    js_tab_destroy(tab);
}

static void test_cancelled_on_navigation(void)
{
    JsTab *tab = js_tab_create(process);
    fake_now = 0;
    js_tab_navigate(tab, html_parse("<p>first", 8), "https://first.example/");
    run(tab, "setTimeout(function () { console.log('old timeout'); }, 0);"
             "setInterval(function () { console.log('old interval'); }, 10, document.body);"
             "setTimeout(function (n) { n.textContent = 'old timer wrote this'; }, 5, document.querySelector('p'));");
    js_tab_navigate(tab, html_parse("<p>second", 9), "https://second.example/");
    free(take_console(tab));
    fake_now = 100;
    check(js_tab_run_timers(tab) == -1, "no_timers_after_navigation", NULL);
    expect_console(tab, "", "old_timers_never_fire");
    check(evaluates_to(tab, "document.querySelector('p').textContent", "second"), "new_page_untouched", NULL);
    run(tab, "setTimeout(function () { console.log('new page timer'); }, 0);");
    js_tab_run_timers(tab);
    expect_console(tab, "new page timer\n", "new_page_timers_work");
    // Closing with timers pending: they go with the page arena (LeakSanitizer checks).
    run(tab, "setInterval(function () {}, 10); setTimeout(function () {}, 99999, {a: [1, 2, 3]});");
    js_tab_destroy(tab);
}

int main(void)
{
    process = js_process_create();
    js_process_set_clock(process, fake_clock, NULL);
    test_order_and_delay();
    test_nested_zero_timeout_waits();
    test_intervals_and_clearing();
    test_long_task_completes();
    test_errors_and_budget();
    test_cancelled_on_navigation();
    js_process_destroy(process);
    return check_summary("js_timers");
}
