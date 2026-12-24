#pragma once

// QA: log fatal exceptions (faulting RVA, registers, return addresses) to mw2coop.log.
void crash_install(void);
// The QA's stack dump request (mw2coop\dumpstacks -> mw2coop\stacks.txt) watched from now on (crash_install starts it too; once only):
// called before the wait for the game window, so a start that hangs before it can be asked for its stacks.
void crash_stack_watch(void);
// Where every other thread of the game is and what called it, a line each (32 bits: also what the database is asked for). No lock is taken: a hung game may hold it.
// tag begins each line; main_thread is named as such (0: none is); busy_ms: the threads' processor time is measured over that long first (0: not).
void crash_threads_to(void *out, const char *tag, unsigned long main_thread, unsigned long busy_ms);
