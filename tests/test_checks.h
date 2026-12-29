#pragma once
// The checks of lazysf2-net-tests and their output, for every source file of the test program.

#include <source_location>
#include <string>
#include <vector>

extern int g_fail;
extern int g_checks;                        // every check made, passed or not
extern std::string g_table_name;            // the running group's name in kGroups, which --group takes
extern std::vector<std::string> g_failed;   // one line per failed check, for the summary
extern std::vector<std::string> g_roots;

double run_seconds();

/// printf that also tracks the test group (the last line that does not start with a space).
void tprintf(const char* fmt, ...);

/// Context for a timing-sensitive check: shown at once with LAZYSF2_TEST_VERBOSE=1, else when a check in the group fails.
void note(const char* fmt, ...);

/// A step several checks depend on failed: logged once, with its cause; later failures in the group point back to it.
void root_cause(const char* fmt, ...);

void expect(bool ok, const char* what, std::source_location loc = std::source_location::current());

/// The summary and the last line of a run in one process; returns its exit code.
int finish();
