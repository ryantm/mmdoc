--------------------------- MODULE StreamingBuild ---------------------------
(* Formal TLA+ specification of mmdoc's fused Stage B+C bounded-window
 * streaming build pipeline (Opt-M1 + Opt-M2):
 *
 * - Workers claim chapters monotonically via atomic fetch-add, render HTML/MD/
 *   search_json, immediately write multi/<chap>/index.md and
 *   multi/<chap>/index.html (with fixed 16-hex placeholder for search_index
 *   hash), then publish (single_html, full_md, search_json) into ring slot
 *   (k - 1) % W once that slot is EMPTY.
 * - A sequential commit thread drains chapters 1..N in exact TOC order into
 *   single/index.html, staged llms-full.txt, and staged search_index.tmp
 *   (feeding XXH64 incrementally), freeing each slot back to EMPTY.
 * - After all N chapters drain with no error, search_index.tmp is renamed to
 *   search_index.<hash>.js, all multi/<chap>/index.html files have their
 *   16-byte hash slot patched via pwrite(), and llms-full.txt + llms.txt are
 *   published atomically LAST.
 * - On any worker or commit error, `failed` is set and all threads wake and
 *   exit cleanly without deadlock and without publishing llms.txt.
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    N,          \* Number of chapters (e.g., 4)
    W,          \* Ring buffer window size (e.g., 2)
    Workers     \* Set of worker IDs (e.g., {"w1", "w2"})

ASSUME N \in Nat /\ N >= 1
ASSUME W \in Nat /\ W >= 1 /\ W <= N

Slots == 0..(W - 1)
SlotOf(k) == (k - 1) % W
PrefixSeq(m) == [i \in 1..m |-> i]

VARIABLES
    nextClaim,      \* 1..(N+1)
    workerChap,     \* [Workers -> 0..N]
    workerDone,     \* [Workers -> BOOLEAN]
    slotState,      \* [Slots -> {"EMPTY", "READY"}]
    slotChap,       \* [Slots -> 0..N]
    multiWritten,   \* SUBSET (1..N)
    multiPatched,   \* SUBSET (1..N)
    commitNext,     \* 1..(N+1)
    commitDone,     \* BOOLEAN
    singleSeq,      \* Seq(1..N)
    llmsFullSeq,    \* Seq(1..N)
    searchSeq,      \* Seq(1..N)
    hashFinalized,  \* BOOLEAN
    llmsPublished,  \* BOOLEAN
    failed,         \* BOOLEAN
    buildResult     \* "RUNNING" | "OK" | "ERR"

vars == <<nextClaim, workerChap, workerDone, slotState, slotChap,
          multiWritten, multiPatched, commitNext, commitDone,
          singleSeq, llmsFullSeq, searchSeq, hashFinalized,
          llmsPublished, failed, buildResult>>

Init ==
    /\ nextClaim = 1
    /\ workerChap = [w \in Workers |-> 0]
    /\ workerDone = [w \in Workers |-> FALSE]
    /\ slotState = [s \in Slots |-> "EMPTY"]
    /\ slotChap = [s \in Slots |-> 0]
    /\ multiWritten = {}
    /\ multiPatched = {}
    /\ commitNext = 1
    /\ commitDone = FALSE
    /\ singleSeq = <<>>
    /\ llmsFullSeq = <<>>
    /\ searchSeq = <<>>
    /\ hashFinalized = FALSE
    /\ llmsPublished = FALSE
    /\ failed = FALSE
    /\ buildResult = "RUNNING"

\* Worker claims next chapter index (only when k < commitNext + W or immediately
\* exits if failed or nextClaim > N).
WorkerClaim(w) ==
    /\ buildResult = "RUNNING"
    /\ ~workerDone[w]
    /\ workerChap[w] = 0
    /\ IF failed \/ nextClaim > N THEN
           /\ workerDone' = [workerDone EXCEPT ![w] = TRUE]
           /\ UNCHANGED <<nextClaim, workerChap, slotState, slotChap,
                          multiWritten, multiPatched, commitNext, commitDone,
                          singleSeq, llmsFullSeq, searchSeq, hashFinalized,
                          llmsPublished, failed, buildResult>>
       ELSE
           \* Backpressure: wait until k < commitNext + W (slot cannot collide
           \* with any earlier uncommitted chapter)
           /\ nextClaim < commitNext + W
           /\ workerChap' = [workerChap EXCEPT ![w] = nextClaim]
           /\ nextClaim' = nextClaim + 1
           /\ UNCHANGED <<workerDone, slotState, slotChap,
                          multiWritten, multiPatched, commitNext, commitDone,
                          singleSeq, llmsFullSeq, searchSeq, hashFinalized,
                          llmsPublished, failed, buildResult>>

\* Worker renders chapter, writes multi HTML/MD, and publishes into ring slot.
WorkerPublishSlot(w) ==
    /\ buildResult = "RUNNING"
    /\ ~workerDone[w]
    /\ workerChap[w] # 0
    /\ LET k == workerChap[w]
           s == SlotOf(k)
       IN IF failed THEN
              \* Abort cleanly without touching ring
              /\ workerChap' = [workerChap EXCEPT ![w] = 0]
              /\ workerDone' = [workerDone EXCEPT ![w] = TRUE]
              /\ UNCHANGED <<nextClaim, slotState, slotChap,
                             multiWritten, multiPatched, commitNext, commitDone,
                             singleSeq, llmsFullSeq, searchSeq, hashFinalized,
                             llmsPublished, failed, buildResult>>
          ELSE
              /\ slotState[s] = "EMPTY"
              /\ slotState' = [slotState EXCEPT ![s] = "READY"]
              /\ slotChap' = [slotChap EXCEPT ![s] = k]
              /\ multiWritten' = multiWritten \union {k}
              /\ workerChap' = [workerChap EXCEPT ![w] = 0]
              /\ UNCHANGED <<nextClaim, workerDone, multiPatched, commitNext,
                             commitDone, singleSeq, llmsFullSeq, searchSeq,
                             hashFinalized, llmsPublished, failed, buildResult>>

\* Worker encounters OOM or I/O error while rendering/writing a chapter.
WorkerFail(w) ==
    /\ buildResult = "RUNNING"
    /\ ~workerDone[w]
    /\ workerChap[w] # 0
    /\ ~failed
    /\ failed' = TRUE
    /\ workerChap' = [workerChap EXCEPT ![w] = 0]
    /\ workerDone' = [workerDone EXCEPT ![w] = TRUE]
    /\ UNCHANGED <<nextClaim, slotState, slotChap, multiWritten, multiPatched,
                   commitNext, commitDone, singleSeq, llmsFullSeq, searchSeq,
                   hashFinalized, llmsPublished, buildResult>>

\* Commit thread drains chapter `commitNext` in strict TOC order.
CommitDrain ==
    /\ buildResult = "RUNNING"
    /\ ~commitDone
    /\ IF failed \/ commitNext > N THEN
           /\ commitDone' = TRUE
           /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState,
                          slotChap, multiWritten, multiPatched, commitNext,
                          singleSeq, llmsFullSeq, searchSeq, hashFinalized,
                          llmsPublished, failed, buildResult>>
       ELSE
           LET s == SlotOf(commitNext)
           IN /\ slotState[s] = "READY"
              /\ slotChap[s] = commitNext
              /\ singleSeq' = Append(singleSeq, commitNext)
              /\ llmsFullSeq' = Append(llmsFullSeq, commitNext)
              /\ searchSeq' = Append(searchSeq, commitNext)
              /\ slotState' = [slotState EXCEPT ![s] = "EMPTY"]
              /\ slotChap' = [slotChap EXCEPT ![s] = 0]
              /\ commitNext' = commitNext + 1
              /\ UNCHANGED <<nextClaim, workerChap, workerDone, multiWritten,
                             multiPatched, commitDone, hashFinalized,
                             llmsPublished, failed, buildResult>>

\* Commit thread hits disk/write error during drain.
CommitFail ==
    /\ buildResult = "RUNNING"
    /\ ~commitDone
    /\ ~failed
    /\ commitNext <= N
    /\ failed' = TRUE
    /\ commitDone' = TRUE
    /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState, slotChap,
                   multiWritten, multiPatched, commitNext, singleSeq,
                   llmsFullSeq, searchSeq, hashFinalized, llmsPublished,
                   buildResult>>

\* After all workers and commit thread join: finalize hash, pwrite patch each
\* multi HTML file, and atomically publish llms-full.txt + llms.txt LAST.
AllJoined ==
    /\ commitDone
    /\ \A w \in Workers : workerDone[w]

FinalizeHash ==
    /\ buildResult = "RUNNING"
    /\ AllJoined
    /\ ~failed
    /\ ~hashFinalized
    /\ hashFinalized' = TRUE
    /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState, slotChap,
                   multiWritten, multiPatched, commitNext, commitDone,
                   singleSeq, llmsFullSeq, searchSeq, llmsPublished,
                   failed, buildResult>>

PatchMultiPage(k) ==
    /\ buildResult = "RUNNING"
    /\ AllJoined
    /\ ~failed
    /\ hashFinalized
    /\ k \in multiWritten
    /\ k \notin multiPatched
    /\ multiPatched' = multiPatched \union {k}
    /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState, slotChap,
                   multiWritten, commitNext, commitDone, singleSeq,
                   llmsFullSeq, searchSeq, hashFinalized, llmsPublished,
                   failed, buildResult>>

PublishAtomic ==
    /\ buildResult = "RUNNING"
    /\ AllJoined
    /\ ~failed
    /\ hashFinalized
    /\ multiPatched = 1..N
    /\ llmsPublished' = TRUE
    /\ buildResult' = "OK"
    /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState, slotChap,
                   multiWritten, multiPatched, commitNext, commitDone,
                   singleSeq, llmsFullSeq, searchSeq, hashFinalized, failed>>

FinishError ==
    /\ buildResult = "RUNNING"
    /\ AllJoined
    /\ failed
    /\ buildResult' = "ERR"
    /\ UNCHANGED <<nextClaim, workerChap, workerDone, slotState, slotChap,
                   multiWritten, multiPatched, commitNext, commitDone,
                   singleSeq, llmsFullSeq, searchSeq, hashFinalized,
                   llmsPublished, failed>>

DoneStutter ==
    /\ buildResult # "RUNNING"
    /\ UNCHANGED vars

Next ==
    \/ \E w \in Workers : WorkerClaim(w) \/ WorkerPublishSlot(w) \/ WorkerFail(w)
    \/ CommitDrain \/ CommitFail
    \/ FinalizeHash
    \/ \E k \in 1..N : PatchMultiPage(k)
    \/ PublishAtomic
    \/ FinishError
    \/ DoneStutter

Spec ==
    /\ Init
    /\ [][Next]_vars
    /\ \A w \in Workers : WF_vars(WorkerClaim(w)) /\ WF_vars(WorkerPublishSlot(w))
    /\ WF_vars(CommitDrain)
    /\ WF_vars(FinalizeHash)
    /\ \A k \in 1..N : WF_vars(PatchMultiPage(k))
    /\ WF_vars(PublishAtomic)
    /\ WF_vars(FinishError)

(* ---- Safety Invariants ---- *)

TypeOK ==
    /\ nextClaim \in 1..(N + 1)
    /\ commitNext \in 1..(N + 1)
    /\ buildResult \in {"RUNNING", "OK", "ERR"}

BoundedInFlight ==
    Cardinality({s \in Slots : slotState[s] = "READY"}) <= W

NoSlotCollision ==
    \A w \in Workers :
        workerChap[w] # 0 =>
            (slotState[SlotOf(workerChap[w])] = "EMPTY" /\
             \A w2 \in Workers : w2 # w => workerChap[w2] # workerChap[w] /\
                 (workerChap[w2] # 0 => SlotOf(workerChap[w2]) # SlotOf(workerChap[w])))

StrictOrderDeterminism ==
    /\ singleSeq = PrefixSeq(commitNext - 1)
    /\ llmsFullSeq = PrefixSeq(commitNext - 1)
    /\ searchSeq = PrefixSeq(commitNext - 1)

ExactHashConsistency ==
    (buildResult = "OK") =>
        /\ llmsPublished
        /\ hashFinalized
        /\ multiWritten = 1..N
        /\ multiPatched = 1..N
        /\ singleSeq = PrefixSeq(N)
        /\ llmsFullSeq = PrefixSeq(N)
        /\ searchSeq = PrefixSeq(N)

AtomicPublishOnError ==
    failed => ~llmsPublished

(* ---- Liveness: Always terminates (no deadlock even on failure) ---- *)
AlwaysTerminates == <>(buildResult \in {"OK", "ERR"})

=============================================================================
