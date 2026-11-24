/* Opaque scheduler state shared only by scheduler clients and opt-in bodies.
 * Keep this declaration out of the default runtime preprocessing stream so
 * accepted immutable prefix objects retain their exact token/CPU ABI. */
#ifndef SE64_EXECUTION_STATE64_H
#define SE64_EXECUTION_STATE64_H
#include <pthread.h>
#include <stdint.h>
typedef struct SeHeap SeHeap;
typedef struct SeExecution SeExecution;
typedef struct SeExecutionTurn SeExecutionTurn;
struct SeExecutionTurn{SeExecution*process;int held;uint64_t quantum;SeHeap*space;uint64_t next_yield;int priority,boost;uint64_t ticket,queued_ns;SeExecutionTurn*queue_next;int parallel;unsigned import_depth;int epoch_active;struct SeCpu*epoch_cpu;
 /* Append-only tail (block_play/compact bodies read only the leading fields,
  * so a grew struct stays binary-compatible with published bundles).
  * yield-to-preempted (SE64_TURN_PREEMPT_FIRST=1): preempt_pending marks a CPU
  * that lost the turn involuntarily at quantum expiry (never a voluntary
  * Sleep(0)/SwitchToThread/PAUSE handoff); enter() consumes it exactly once and
  * publishes the front_serial marker while the CPU waits for re-admission. */
 int preempt_pending;uint64_t front_serial;
 /* R21 se64-glm-handoff1 (opt-in waiter_mode, se64.nt '2w'): a queued waiter parks on its
  * OWN condition variable instead of the shared `served` one, so a leaving holder can wake
  * exactly the next ticket holder (no thundering herd). wait_private is written under
  * process->queue and only while the waiter is parked on wait_cond; it tells the releaser
  * which channel the waiter is sleeping on (a waiter that queued before the mode flipped
  * still sleeps on `served`). Zero-initialized turns lazily initialize the condvar under
  * the same mutex, so existing embeddings need no new setup call. Append-only tail, same
  * compatibility law as preempt_pending/front_serial above. */
 pthread_cond_t wait_cond;int wait_cond_ready,wait_private;};
#endif
