/* Minimal test support: each program runs its tests and reports failures. */
#ifndef CHECK_H
#define CHECK_H

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int check_failures;

#define CHECK(cond)                                                       \
	do {                                                              \
		if (!(cond)) {                                            \
			printf("  %s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			check_failures++;                                 \
		}                                                         \
	} while (0)
#define CHECK_U64(actual, expected)                                       \
	do {                                                              \
		uint64_t a_ = (actual), e_ = (expected);                  \
		if (a_ != e_) {                                           \
			printf("  %s:%d: %s is %" PRIu64 ", expected %" PRIu64 "\n", \
			       __FILE__, __LINE__, #actual, a_, e_);      \
			check_failures++;                                 \
		}                                                         \
	} while (0)
#define CHECK_STR(actual, expected)                                       \
	do {                                                              \
		const char *a_ = (actual), *e_ = (expected);              \
		if (strcmp(a_, e_)) {                                     \
			printf("  %s:%d: %s is \"%s\", expected \"%s\"\n", \
			       __FILE__, __LINE__, #actual, a_, e_);      \
			check_failures++;                                 \
		}                                                         \
	} while (0)
#define CHECK_NEAR(actual, expected) \
	CHECK(fabs((actual) - (expected)) < 1e-6 * (1 + fabs(expected)))

#define RUN(test)                                                         \
	do {                                                              \
		int before_ = check_failures;                             \
		test();                                                   \
		printf("%s %s\n", check_failures == before_ ? "ok  " : "FAIL", \
		       #test);                                            \
	} while (0)
#define TEST_RESULT() (check_failures ? 1 : 0)

#endif
