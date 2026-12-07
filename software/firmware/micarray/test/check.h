/* Minimal test helpers for the host build. */
#ifndef MICARRAY_CHECK_H
#define MICARRAY_CHECK_H

#include <math.h>
#include <stdio.h>

static int check_failed, check_total;
static const char *check_name;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("  %s:%d: %s: CHECK(%s)\n", __FILE__, __LINE__, check_name, #cond); \
		check_failed++; \
		return; \
	} \
} while (0)

#define CHECK_NEAR(value, want, tol) do { \
	const double check_v = (value), check_w = (want); \
	if (!(fabs(check_v - check_w) <= (tol))) { \
		printf("  %s:%d: %s: %s = %.4f, want %.4f +- %.4f\n", __FILE__, __LINE__, \
		       check_name, #value, check_v, check_w, (double)(tol)); \
		check_failed++; \
		return; \
	} \
} while (0)

/* Non-returning form for helpers that return a value; reports only the first miss. */
#define EXPECT(cond) do { \
	static int expect_seen; \
	if (!(cond)) { \
		if (!expect_seen++) \
			printf("  %s:%d: %s: EXPECT(%s)\n", __FILE__, __LINE__, check_name, #cond); \
		check_failed++; \
	} \
} while (0)

#define RUN(fn) do { \
	const int check_before = check_failed; \
	check_name = #fn; \
	check_total++; \
	fn(); \
	printf("%s %s\n", check_failed == check_before ? "ok  " : "FAIL", #fn); \
} while (0)

static int check_summary(void)
{
	printf("%d/%d passed\n", check_total - check_failed, check_total);
	return check_failed != 0;
}

#endif
