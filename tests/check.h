// Shared by the C host suites: one PASS/FAIL line per check and a closing
// "passed N failed N skipped N" line that tests/run.sh and the logs quote verbatim.
#ifndef BROWSER_TESTS_CHECK_H
#define BROWSER_TESTS_CHECK_H

#include <stdio.h>

static int passed_count;
static int failed_count;
static int skipped_count;

static void check(int condition, const char *test_name, const char *detail)
{
    if (condition) {
        passed_count++;
        printf("PASS %s\n", test_name);
    } else {
        failed_count++;
        printf("FAIL %s: %s\n", test_name, detail ? detail : "");
    }
    // A hang or crash in the next case must not swallow the lines before it.
    fflush(stdout);
}

static int check_summary(const char *suite)
{
    printf("suite %s: passed %d failed %d skipped %d\n", suite, passed_count, failed_count, skipped_count);
    return failed_count == 0 ? 0 : 1;
}

#endif
