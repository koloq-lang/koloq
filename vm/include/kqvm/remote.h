/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A call between two nodes (Actor Mesh 3.4, 3.5; annex A.9 r. 18 to 31): what a call through a
 * proxy writes on its link, what a MESSAGE that comes in becomes, and how its REPLY comes back.
 *
 * GOING OUT. A call through a proxy that has a link becomes a MESSAGE: its method by three names
 * -- the canonical name of the type that declares it, its name, the fingerprint of its signature
 * --, its arguments written as an image writes values, its sequence for the pair of its sender and
 * the proxy. A call that waits for its reply keeps a correlation of this process, which the
 * MESSAGE carries: the REPLY names it, and the value it holds is read in a transit heap and given to
 * the waiter as any reply. Nothing leaves when an argument has no writing, when the message is
 * larger than a link carries (MessageTooLargeException), when the link's queue is full
 * (LinkSaturatedException; a call without a reply is dropped and counted).
 *
 * COMING IN. A MESSAGE is for an actor of this node bound to its identity (kqvm_remote_bind): its
 * method found in its class by the three names, its arguments read in transit heaps, then posted
 * to its mailbox as a message without a sender, which carries its link and its caller's
 * correlation: its reply goes back as a REPLY (kqvm_remote_reply_write). A message for no actor here is
 * answered NOT-HERE; a method unknown, an epoch past, a caller that is not the link's node, a
 * value unreadable are REFUSALs. A message of a sequence older than the last one taken from the
 * same sender is dropped and counted (3.5 r. 16 ter).
 *
 * THE LOSS. A link lost fails every call waiting on it (ActorUnreachableException); a REFUSAL
 * fails the call it names with the exception its reason gives. */
#ifndef KQVM_REMOTE_H
#define KQVM_REMOTE_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/actor.h"

struct kqvm_cpu;

/* The longest identity an actor is bound to or known by, in bytes, its end included. */
#define KQVM_REMOTE_URL_MAX 512u

/* The calls between nodes made for the program `cpu` runs (its types and globals): the links'
 * frames and losses taken from here on. Once per process; again is nothing. */
void kqvm_remote_start(struct kqvm_cpu* cpu);

/* The actor `actor_id` known from the links by its identity `url` at `epoch`, of the incarnation
 * that began at the epoch `since` (3.1 r. 8, 15 bis, 15 ter): a MESSAGE for `url` is its -- one of
 * an epoch before `since` is refused as stale, one after `epoch` answered NOT-HERE --, and a
 * reference to it leaves by `url`. KQVM_REMOTE_BIND_TAKEN when
 * another actor is bound to `url` (one actor to an identity, 3.1 r. 16); KQVM_REMOTE_BIND_FAILED
 * when out of memory, or before kqvm_remote_start. */
enum { KQVM_REMOTE_BIND_FAILED = 0, KQVM_REMOTE_BIND_OK = 1, KQVM_REMOTE_BIND_TAKEN = 2 };
int kqvm_remote_bind(kqvm_actor_registry_t* reg, uint64_t actor_id, const char* url, uint64_t epoch, uint64_t since);

/* The identity `url` bound to no actor any more: a MESSAGE for it is answered NOT-HERE. 0 when
 * no actor was bound to it. */
int kqvm_remote_unbind(const char* url);

/* The actor of the identity `url` is on the node `node` now (net.link.moved): unbound here when it
 * was, and a MESSAGE for `url` is answered NOT-HERE naming `node`, which its caller's proxy follows
 * (4.8 r. 13 bis, 13 ter). A later kqvm_remote_bind of `url` forgets it; the last node said wins.
 * 0 when out of memory, or before kqvm_remote_start. */
int kqvm_remote_moved(const char* url, const char* node);

/* The identity of the actor `id` -- one bound on this node (kqvm_remote_bind), or a proxy's -- in
 * `url` (`cap` bytes) and *epoch: 1. 0 when it has none: an actor spawned and never bound, whose
 * reference does not leave its node (3.1 r. 10; 3.4 r. 13). */
int kqvm_remote_identity_of(kqvm_actor_registry_t* reg, uint64_t id, char* url, size_t cap, uint64_t* epoch);

/* The caller of a message of this process (lang.actor.call_origin; 7.6 r. 14), as the text a call from
 * another node keeps (kqvm_actor_message_t.caller): the program outside a message (`in_message` 0)
 * or for the root's messages, the runtime for a message without a sender (a timer, a watch's
 * news, a lifecycle message), an actor else -- by its identity when it is bound. Its package and
 * namespace are what the program gave (kqvm_link_set_identity), its node this one's. Malloc'd; NULL
 * when out of memory. */
char* kqvm_remote_caller_of(kqvm_actor_registry_t* reg, int in_message, uint64_t sender);

/* The actor bound on this node to the identity `url`; KQVM_ACTOR_NIL when none is. */
uint64_t kqvm_remote_bound(const char* url);

/* What the identity `url` at `epoch`, held by `contract`, becomes on this node (3.4 r. 12): the
 * actor bound under it here, or else its proxy -- which goes by `link` when it had no link yet. 0
 * when out of memory. `reg` NULL: the registry of the program kqvm_remote_start was given. */
uint64_t kqvm_remote_reference(kqvm_actor_registry_t* reg, uint64_t link, const char* url, uint64_t epoch,
                              const char* contract);

/* A call through the proxy `proxy`, whose link is `link` and whose actor is `url` at `epoch`, held
 * by `contract`: `method` (a method id of kqvm_vm_actor_post) with the `n` values `vals` of
 * `cpu`'s heap. What kqvm_vm_actor_post gives (KQVM_POST_*); with a reply, its correlation in
 * *out_correlation. KQVM_POST_UNCROSSABLE sets `cpu->post_refusal` and `cpu->crossing_refused`. */
int kqvm_remote_post(struct kqvm_cpu* cpu, uint64_t proxy, uint64_t link, const char* url, uint64_t epoch,
                    const char* contract, uint64_t method, const kqvm_val_t* vals, uint32_t n,
                    kqvm_actor_msg_kind_t kind, uint64_t* out_correlation);

/* The reply of `actor`'s message from another node, written as a REPLY: `value`, of its heap, or,
 * `failed`, the exception at `exception` (an address of its heap). Written where a reply of this
 * process is captured -- the value out of the handler's frame, the exception before onError --
 * and sent after the hooks, as a reply of this process is delivered: the frame (malloc'd, in
 * *frame) and the link it goes by, which kqvm_remote_reply_send takes; 0 when nothing could be
 * written. A value with no writing (a future, a stream) is answered RemoteFailureException. */
uint64_t kqvm_remote_reply_write(kqvm_actor_t* actor, int failed, kqvm_val_t value, uint64_t exception, uint8_t** frame,
                                size_t* frame_len);
void kqvm_remote_reply_send(uint64_t link, uint8_t* frame, size_t frame_len);

/* The messages that came too late for their sequence and were dropped (3.5 r. 16 ter). */
uint64_t kqvm_remote_late_dropped(void);

/* The calls from another node whose delay ended before they ran, and were dropped (3.5 r. 12);
 * kqvm_remote_note_expired counts one more. */
uint64_t kqvm_remote_expired_dropped(void);
void kqvm_remote_note_expired(void);

/* This node's call `correlation` given up by its caller (its delay ended, its future cancelled):
 * no longer waited for, and a CANCEL sent to the actor's node (2.4 r. 4). Nothing for a call that
 * did not leave the node or was answered already. */
void kqvm_remote_abandon(uint64_t correlation);

/* ---- The calls held (net.link's Holder) -----------------------------------------------------

   A reference marked as held (kqvm_remote_hold) keeps the calls a reference refuses: one that
   cannot leave -- no link open to its node -- and one its node answers NOT-HERE with no node to
   follow. Their MESSAGEs are kept as written, by the actor's identity, in the order they were
   written, those without a reply too; the bytes kept for one node are bounded as a link's queue
   is (kqvm_link_queue_limit): past it the send is refused, KQVM_REFUSAL_HELD_FULL. The first call
   held for an identity tells its holder, once, by a notice; from then on every call to the
   identity, through any proxy, marked or not, is held behind the others -- it shares their
   sequence, and would make them come late --, until kqvm_remote_deliver sends them or
   kqvm_remote_fail fails them. A call held waits as one that left: its delay or its cancellation takes its
   message back (kqvm_remote_abandon). A call that left when its link is lost is not held: it
   may have been handled. Nor is a call whose reference's holder stopped: it is refused as
   through a reference nobody marked, and the calls held for a holder that stops, or that cannot
   be told, fail as unreachable (kqvm_remote_holder_gone). A call made, or answered NOT-HERE,
   while its held calls are delivered reads where its reference goes under the lock of the
   delivery: it is held with them, or goes behind them to the same place, at the same epoch. A
   call answered NOT-HERE past the bound fails with LinkSaturatedException when it waits. */

/* The reference `reference` marked as held, for the actor running on `cpu`, which is told of the
 * calls held through it: its method `__on_held(notice : int64)` posted, once per proxy held. The
 * first holder of a reference stays while it lives. 1; also for an actor of this node, which is
 * always reached and has nothing to mark. 0 for nil, a proxy forgotten, an actor without `__on_held`, or out of
 * memory. Called on the holder's own thread. */
int kqvm_remote_hold(struct kqvm_cpu* cpu, uint64_t reference);

/* What the notice `id` says: the identity held (`node` 0) or the node its reference went to
 * (`node` 1, "" for none) into `out`. 0 for a notice unknown. */
int kqvm_remote_notice_text(uint64_t id, int node, char* out, size_t cap);
/* The epoch of the identity the notice `id` names, and the notice freed: read last. 0 for a
 * notice unknown. */
uint64_t kqvm_remote_notice_take(uint64_t id);

/* The calls held for the identity `url` sent by `link`, in order, for the actor at `epoch` -- their
 * MESSAGEs written again with it, their delay less by the time they were held --, and the
 * references held go by `link`, at `epoch`, from then on. How many are still held: 0 when all
 * left (or none was held), more when the link's queue filled or the link was lost meanwhile --
 * the identity stays held, and a later call sends the rest. A call that cannot be written for
 * its new place fails alone, as unreachable, and does not keep the ones behind it. -1, and
 * nothing done, when `link` is not open. */
int64_t kqvm_remote_deliver(const char* url, uint64_t link, uint64_t epoch);

/* The link of a node to itself, which has no socket: a frame posted to it is read by this node in
 * the order it was posted, as one that came from a peer, and its answers come back the same way.
 * What kqvm_remote_deliver_local sends the calls held by. */
#define KQVM_REMOTE_LOOPBACK UINT64_MAX

/* Whether `link` is open: a link of kqvm_link_is_open, or the loopback, always. */
int kqvm_remote_link_open(uint64_t link);

/* The calls held for the identity `url` sent to the actor `actor` of this node, bound at `epoch`
 * (kqvm_remote_bind): in the order they were made, by the loopback; its references held then go
 * there, and the calls after them reach it. A call that waits has its delay less by the time it
 * was held. When the actor's mailbox has no room, the calls not sent stay held, in order.
 * How many calls are still held for `url` (0: all left, or none was held); -1, and nothing done,
 * when `actor` is not an actor of this node that lives. */
int64_t kqvm_remote_deliver_local(const char* url, uint64_t actor, uint64_t epoch);

/* The most the calls held for a node may keep, in bytes: the bound of a link's queue until
 * kqvm_remote_set_held_limit gave another (0 gives that back). */
size_t kqvm_remote_held_limit(void);
void kqvm_remote_set_held_limit(size_t bytes);

/* Why the calls held for an identity fail (kqvm_remote_fail). */
#define KQVM_REMOTE_FAIL_UNREACHABLE 1
#define KQVM_REMOTE_FAIL_STALE 2
#define KQVM_REMOTE_FAIL_FACTORY 3   /* the factory of the actor failed */
#define KQVM_REMOTE_FAIL_NO_NODE 4   /* no node accepts the actor */

/* The calls held for the identity `url` failed, and its references held no more: each call that
 * waits raises the unreachable class of its reference, nothing of it handled -- its `detail` says
 * why for the last two reasons --, or StaleReferenceException for KQVM_REMOTE_FAIL_STALE; one
 * without a reply is dropped and counted. How many. */
int64_t kqvm_remote_fail(const char* url, int reason);

/* The actor `actor` stopped for good: when it was a holder, the calls held for it fail as
 * unreachable, nothing of them handled, and its notices unread are dropped. Nothing for any other
 * actor. */
void kqvm_remote_holder_gone(uint64_t actor);

/* The wait chain of the message `actor` begins (3.5 r. 20), as it came from another node (NULL for
 * none): copied, and the one before freed. */
void kqvm_remote_set_chain(kqvm_actor_t* actor, const char* chain);

/* 1 when an await of `cpu` on its local actor `target_id` would close a cycle of waits through
 * another node -- the target is in a wait chain come with a message that one of its waiters
 * handles: `cpu->post_refusal` and `cpu->crossing_refused` then name it (KQVM_REFUSAL_DEADLOCK).
 * Nothing to look at, and 0, while no such message runs. */
int kqvm_remote_closes_chain(struct kqvm_cpu* cpu, uint64_t target_id);

/* The link open now to the node `lost` linked to, a link since lost: the latest one open to
 * that peer, or 0 when there is none. What a proxy goes by once its own link is lost (3.4 r. 19). */
uint64_t kqvm_remote_link_after(uint64_t lost);

/* The node `node` declared lost now, `cause` why (net.link.declare_lost): the watches of its actors
 * told `gone` (LOST), their `detail` "node '<node>' lost: <cause>". Without it, a node whose link is
 * lost is declared so when no link to it opens again within [membership] retired_after. 0 when
 * no link was ever made in this process. */
int kqvm_remote_declare_lost(const char* node, const char* cause);

/* The membership's thread stopped and its table freed, before the scheduler goes. */
void kqvm_remote_stop(void);

/* What the ActorTimeoutException of `cpu`'s wait on `target` (an actor or a proxy; 0: unknown) says, ended
 * at `limit_ms` -- `inherited` 1: by the deadline of its chain of callers, 2: by the remote default
 * (an `await` of another node's actor that nothing else bounds), else by its own delay: its
 * message into `text`, the actor that set the limit into `origin` (its URL, or its class), and, as
 * returned, the names of chain() each ended by '\n', the first caller first, then the actor called
 * (malloc'd; NULL when out of memory). Works with no link opened too. */
char* kqvm_remote_timeout_describe(struct kqvm_cpu* cpu, uint64_t target, uint32_t limit_ms, int inherited,
                                  char* text, size_t text_cap, char* origin, size_t origin_cap);

#endif
