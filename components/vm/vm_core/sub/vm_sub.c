#include "vm_sub.h"
#include <string.h>
#include "cmd.h"
#include "data_matrix.h"
#include "esp_log.h"
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "freertos/FreeRTOS.h"
#include "vm_router.h"
#include "sys_session.h"
#include "utils.h"
#include "vm_exec.h"
#include "vm_obj_access.h"
#include "vm_obj_dyn.h"
#include "vm_store.h"
#include "vm_wire.h"

/**
 * @file vm_sub.c
 * @brief Object subscriptions and telemetry: the subscribed objects are walked after each pass, and every change goes
 * out of the VM's port to the subscriber (vm_sub.h).
 */
#define TAG __FILE_NAME__

/* Deepest PTR nesting walked below a subscribed object. */
#define SUB_MAX_DEPTH 8u

/* Frame header (op, record count): the data of a PUSH out of the port of MODULE_ID_VM, [hdr PUSH, MODULE_ID_VM] before it. */
#define SUB_FRAME_HDR_LEN 2u
/* Value record head (vm_wire_data_t) and describe record without its name
   (vm_wire_obj_t): the DATA / ADD_OBJECTS layouts. */
#define SUB_VALUE_HDR_LEN sizeof(vm_wire_data_t)
#define SUB_DESC_HDR_LEN  sizeof(vm_wire_obj_t)

/* ---------------------------------------------------------------------------
 * Subscription list
 *
 * The list is written by the interface task and read by the VM task. A new
 * list is staged under s_mux and taken over by the VM task at the start of its
 * next sample (or at once, under the program barrier, while the VM is
 * stopped), so the scan never sees a half-written list.
 * ------------------------------------------------------------------------- */

/** @brief Guards the staged list (s_list.pending*, by) against the interface task. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/** @brief Who a list is for. */
typedef struct {
  uint8_t peer;      // who subscribed (CMD_SRC_*)
  bool has_session;  // over its session: the frames go there, and none is made while it is closed
} subscriber_t;

/** @brief The subscription lists: the staged one and the one the sample scans. */
static struct {
  subscriber_t by;  // whose the last list is, staged or taken over

  uint16_t pending_ids[CONFIG_VM_SUB_MAX_SUBSCRIBERS];  // staged list
  uint16_t pending_count;
  bool pending;                                         // a staged list waits for the VM task

  uint16_t subscribed_ids[CONFIG_VM_SUB_MAX_SUBSCRIBERS];  // the list the sample scans
  uint16_t sub_count;
  subscriber_t subscriber;
} s_list;

/* ---------------------------------------------------------------------------
 * Tracking table
 *
 * One entry per object reachable from the subscriptions: what was last sent.
 * Keyed by handle, so a pass needs no ID lookups (an arena ID is a registry
 * scan); the ID is looked up once, when the entry is made. A heap object's
 * handle can be freed and reused by another heap object, so its cached ID is
 * re-checked against the heap register (O(1)) every pass.
 *
 * An entry records what was handed to the stream. With nobody to send to (the
 * subscriber's session closed; no port linked, for one with no session) nothing
 * is sampled, so the table keeps what was last sent and whoever comes back gets
 * every change since. What an open port loses on its way (a busy
 * line) is not known here: like a watch's entry (sys_watch.md), it counts as
 * sent, and the next change sends the object again.
 *
 * Open addressing, linear probing, sized for a load of at most 2/3. Entries
 * not reached in a pass are removed at its end.
 * ------------------------------------------------------------------------- */

#define SUB_SLOTS (CONFIG_VM_SUB_MAX_TRACKED + CONFIG_VM_SUB_MAX_TRACKED / 2u)
/* track_t.head: 15-bit header hash | the seen flag */
#define SUB_HEAD_HASH 0x7FFFu
#define SUB_SEEN      0x8000u /* reached in this pass */

/** @brief One tracking entry: what was last sent for an object. */
typedef struct {
  vm_obj_h obj;    /* NULL: free slot */
  vm_pass_t from;  /* the window open when its value was last sent (vm_obj_changed_since) */
  uint16_t id;     /* wire ID (VM_OBJ_ID_DYN_BIT set for heap objects) */
  uint16_t head;   /* hash of the header last described | SUB_SEEN */
} track_t;

/** @brief The tracking table: open-addressed slots and their count. */
static struct {
  track_t slots[SUB_SLOTS];
  uint16_t count;
  bool full_reported;
} s_track U_PSRAM_BSS;

/* ---------------------------------------------------------------------------
 * Frames
 *
 * Two frames are filled side by side: describe records (ADD_OBJECTS layout, heap
 * objects) and value records (DATA layout). A value frame goes out only after
 * every describe queued before it, so the app never gets a value for an object
 * it can't interpret. Static: only one sample runs at a time (the VM task, or
 * the interface task under the program barrier).
 * ------------------------------------------------------------------------- */

/* A frame's limit: the buffer, or less when a PUSH carries less. */
#define SUB_FRAME_CAP ((size_t)(CONFIG_VM_SUB_MAX_FRAME_LEN < CMD_DATA_MAX ? CONFIG_VM_SUB_MAX_FRAME_LEN : CMD_DATA_MAX))
/* An empty frame takes any one record: a describe with the longest name, a value record with one element. */
_Static_assert(SUB_FRAME_CAP >= SUB_FRAME_HDR_LEN + SUB_DESC_HDR_LEN + VM_OBJ_NAME_MAX &&
                   SUB_FRAME_CAP >= SUB_FRAME_HDR_LEN + SUB_VALUE_HDR_LEN + sizeof(uint64_t),
               "CONFIG_VM_SUB_MAX_FRAME_LEN is too small for one telemetry record");

/** @brief A frame being filled: its bytes, their length, the record count and the op of its PUSH. */
typedef struct {
  uint8_t buf[CONFIG_VM_SUB_MAX_FRAME_LEN];
  size_t len;
  uint8_t count;
  uint8_t packet;
} sub_frame_t;

/**
 * @brief Passes on a telemetry frame of another board, which a client subscribed to through this one, to every linked
 * port (the clients' sessions) but the one it came from.
 * @param self Telemetry port.
 * @param from Port the frame came from.
 * @param flags Frame flags, passed on.
 * @param data  Frame bytes.
 * @param len   Length of @p data in bytes.
 */
static void vm_stream_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                         uint32_t len) {
  data_matrix_send_except(self, from, flags, data, len);
}

/* The telemetry out, to its subscriber; other boards' in, passed on over the links. */
static data_matrix_port_t s_port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_VM), .in = vm_stream_in};

/** @brief The two frames being filled, describe records and value records, and where they go. */
static struct {
  data_matrix_port_id_t to;  // the subscriber's sub-port, 0: it has no session
  sub_frame_t desc;
  sub_frame_t value;
} s_frames;

/**
 * @brief Starts an empty frame: the header (op and a zero record count).
 * @param f      Frame to start.
 * @param packet Op of the frame (VM_OP_ADD_OBJECTS or VM_OP_DATA).
 */
static void frame_init(sub_frame_t* f, uint8_t packet) {
  f->packet = packet;
  f->buf[0] = packet;
  f->buf[1] = 0;
  f->len = SUB_FRAME_HDR_LEN;
  f->count = 0;
}

/**
 * @brief Pushes a frame out of the telemetry port and starts it again. A frame with no records is not sent.
 * @param f Frame to send.
 */
static void frame_send(sub_frame_t* f) {
  if (f->count == 0) return;
  f->buf[1] = f->count;
  ESP_LOGD(TAG, "TX 0x%02X: %u records (%u bytes)", (unsigned)f->packet, (unsigned)f->count, (unsigned)f->len);
  data_matrix_push_to(&s_port, s_frames.to, 0, NULL, 0, f->buf, (uint32_t)f->len);
  frame_init(f, f->packet);
}

/* Send describes, then the values that may reference them. */
static void flush_values(void) {
  frame_send(&s_frames.desc);
  frame_send(&s_frames.value);
}

/**
 * @brief Tells whether a record of @p need bytes fits in a frame.
 * @param f    Frame.
 * @param need Bytes the record takes, its head included.
 * @return true when the frame has room for the bytes and one more record.
 */
static inline bool frame_fits(const sub_frame_t* f, size_t need) {
  return f->count < UINT8_MAX && f->len + need <= SUB_FRAME_CAP;
}

/* ---------------------------------------------------------------------------
 * Header hash (FNV-1a) of the object's shape as the app sees it. A value's
 * change is tracked by the object's window (vm_obj.h).
 * ------------------------------------------------------------------------- */

#define FNV_INIT 2166136261u

/**
 * @brief Folds @p n bytes into an FNV-1a hash.
 * @param h Running hash (FNV_INIT to start).
 * @param p Bytes.
 * @param n Number of bytes.
 * @return The updated hash.
 */
static inline uint32_t fnv(uint32_t h, const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    h = (h ^ p[i]) * 16777619u;
  }
  return h;
}

/**
 * @brief Hashes an object's header as the app sees it: type, size and name. The flags are not part of it.
 * @param o Object.
 * @return The hash, in SUB_HEAD_HASH's range.
 */
static uint16_t head_hash(vm_obj_h o) {
  uint8_t shape[4] = {(uint8_t)o->head.payload_size, (uint8_t)(o->head.payload_size >> 8), o->head.d.obj_t,
                      o->head.f.tagged ? o->head.d.name_size : 0};
  uint32_t h = fnv(FNV_INIT, shape, sizeof(shape));
  if (shape[3]) h = fnv(h, o->payload + o->head.payload_size, shape[3]);
  return (uint16_t)((h ^ (h >> 16)) & SUB_HEAD_HASH);
}

/* ---------------------------------------------------------------------------
 * Tracking table operations
 * ------------------------------------------------------------------------- */

/**
 * @brief Returns the home slot of an object in the tracking table (multiplicative hash of its handle).
 * @param o Object handle.
 * @return Slot index in [0, SUB_SLOTS).
 */
static inline uint32_t slot_of(vm_obj_h o) {
  uint32_t k = (uint32_t)(uintptr_t)o >> 2;
  return (k * 2654435761u) % SUB_SLOTS;
}

/**
 * @brief Empties the tracking table.
 */
static void track_clear(void) {
  memset(s_track.slots, 0, sizeof(s_track.slots));
  s_track.count = 0;
  s_track.full_reported = false;
}

/**
 * @brief Returns the tracking entry of an object, creating it when missing.
 *
 * A heap handle can be freed and reused, so an entry whose cached ID no longer matches the handle is re-keyed.
 * @param o      Object handle.
 * @param[out] is_new Set true when nothing has been sent for the object yet (new entry, or a re-keyed one).
 * @return The entry, or NULL when the table is full (ERR_FULL is reported once, until the table is cleared).
 */
static track_t* track_get(vm_obj_h o, bool* is_new) {
  uint32_t i = slot_of(o);
  while (s_track.slots[i].obj) {
    if (s_track.slots[i].obj == o) {
      track_t* t = &s_track.slots[i];
      /* A heap handle can be freed and handed to another heap object. */
      if ((t->id & VM_OBJ_ID_DYN_BIT) && vm_obj_dyn_get_by_id(t->id & (uint16_t)~VM_OBJ_ID_DYN_BIT) != o) {
        t->id = vm_obj_get_id(o);
        *is_new = true;
      } else {
        *is_new = false;
      }
      return t;
    }
    i = (i + 1u) % SUB_SLOTS;
  }

  if (s_track.count >= CONFIG_VM_SUB_MAX_TRACKED) {
    if (!s_track.full_reported) {
      s_track.full_reported = true;
      err_report(ERR_NEW(ERR_FULL, .max = CONFIG_VM_SUB_MAX_TRACKED));
    }
    return NULL;
  }
  s_track.slots[i] = (track_t){.obj = o, .from = 0, .id = vm_obj_get_id(o), .head = 0};
  s_track.count++;
  *is_new = true;
  return &s_track.slots[i];
}

/**
 * @brief Returns the wire ID of an object, from its tracking entry when it has one.
 * @param o Object handle, or NULL.
 * @return The wire ID, or VM_ID_NONE for NULL.
 */
static uint16_t wire_id(vm_obj_h o) {
  if (!o) return VM_ID_NONE;
  uint32_t i = slot_of(o);
  while (s_track.slots[i].obj) {
    if (s_track.slots[i].obj == o) return s_track.slots[i].id;
    i = (i + 1u) % SUB_SLOTS;
  }
  return vm_obj_get_id(o);
}

/**
 * @brief Drops the entries not reached in this pass and clears the seen mark on the rest.
 *
 * Backward-shift deletion keeps every probe chain intact without tombstones.
 */
static void track_sweep(void) {
  for (uint32_t i = 0; i < SUB_SLOTS;) {
    if (!s_track.slots[i].obj) {
      i++;
      continue;
    }
    if (s_track.slots[i].head & SUB_SEEN) {
      s_track.slots[i].head &= (uint16_t)~SUB_SEEN;
      i++;
      continue;
    }
    uint32_t hole = i;
    uint32_t j = i;
    for (;;) {
      j = (j + 1u) % SUB_SLOTS;
      if (!s_track.slots[j].obj) break;
      uint32_t home = slot_of(s_track.slots[j].obj);
      /* Entry j may move into the hole if its home is not in (hole, j]. */
      bool stays = (hole <= j) ? (hole < home && home <= j) : (hole < home || home <= j);
      if (!stays) {
        s_track.slots[hole] = s_track.slots[j];
        hole = j;
      }
    }
    s_track.slots[hole].obj = NULL;
    s_track.count--;
    /* Slot i now holds a shifted entry (or is free): look at it again. */
  }
}

/* ---------------------------------------------------------------------------
 * Records
 * ------------------------------------------------------------------------- */

/**
 * @brief Appends a describe record (vm_wire_obj_t, then the name) to the describe frame.
 *
 * Same layout as an ADD_OBJECTS record, so the app parses both with one decoder.
 * @param t Tracking entry of the object (its wire ID).
 * @param o Object.
 */
static void emit_describe(const track_t* t, vm_obj_h o) {
  uint16_t id = t->id;
  uint8_t name_len = o->head.f.tagged ? o->head.d.name_size : 0;
  size_t need = SUB_DESC_HDR_LEN + name_len;
  if (!frame_fits(&s_frames.desc, need)) frame_send(&s_frames.desc);

  vm_wire_obj_t rec = {.id = id, .head = vm_wire_head_pack(&o->head, name_len)};
  uint8_t* p = s_frames.desc.buf + s_frames.desc.len;
  memcpy(p, &rec, sizeof(rec));
  if (name_len) memcpy(p + SUB_DESC_HDR_LEN, o->payload + o->head.payload_size, name_len);
  s_frames.desc.len += need;
  s_frames.desc.count++;
}

/**
 * @brief Appends the value of an object to the value frame, in as many records as the frame needs.
 *
 * A record is vm_wire_data_t, then the data. An object larger than a frame goes out in several records; start_idx counts
 * elements (a PTR element is its child's u16 ID).
 * @param t Tracking entry of the object (its wire ID).
 * @param o Object.
 */
static void emit_value(const track_t* t, vm_obj_h o) {
  uint16_t id = t->id;
  bool is_ptr = (vm_obj_t_e)o->head.d.obj_t == VM_OBJ_PTR;
  uint16_t items = vm_obj_get_items_cnt(o);
  size_t elem = is_ptr ? VM_OBJ_PTR_WIRE_SIZE : vm_obj_get_type_size(o);
  if (elem == 0) return;

  uint16_t start = 0;
  do {
    if (!frame_fits(&s_frames.value, SUB_VALUE_HDR_LEN + (items ? elem : 0))) flush_values();

    size_t room = (SUB_FRAME_CAP - s_frames.value.len - SUB_VALUE_HDR_LEN) / elem;
    uint16_t n = (uint16_t)((size_t)(items - start) < room ? (size_t)(items - start) : room);
    uint16_t byte_len = (uint16_t)(n * elem);

    vm_wire_data_t rec = {.id = id, .start_idx = start, .byte_len = byte_len};
    uint8_t* p = s_frames.value.buf + s_frames.value.len;
    memcpy(p, &rec, sizeof(rec));
    if (is_ptr) {
      vm_obj_h* children = (vm_obj_h*)o->payload;
      for (uint16_t k = 0; k < n; k++) {
        const uint16_t cid = wire_id(children[start + k]);
        memcpy(p + SUB_VALUE_HDR_LEN + k * VM_OBJ_PTR_WIRE_SIZE, &cid, sizeof(cid));
      }
    } else if (byte_len) {
      memcpy(p + SUB_VALUE_HDR_LEN, o->payload + (size_t)start * elem, byte_len);
    }
    s_frames.value.len += SUB_VALUE_HDR_LEN + byte_len;
    s_frames.value.count++;
    start = (uint16_t)(start + n);
  } while (start < items);
}

/* ---------------------------------------------------------------------------
 * Walk
 *
 * Post-order: children are tracked (and their IDs known) before their parent's
 * value is sent. A PTR's value is its list of child IDs, so a child swapped
 * for another one (a link marks the PTR changed) resends the parent. Every
 * object is visited once per pass however many subscriptions reach it.
 * ------------------------------------------------------------------------- */

/**
 * @brief Walks an object and its PTR children (post-order) and sends what changed since its last value.
 * @param o     Object to walk, or NULL.
 * @param depth Nesting depth below the subscribed object; objects deeper than SUB_MAX_DEPTH are skipped.
 */
static void walk(vm_obj_h o, uint8_t depth) {
  if (!o || depth > SUB_MAX_DEPTH) return;

  bool is_new;
  track_t* t = track_get(o, &is_new);
  if (!t || t->id == VM_ID_NONE) return;
  if (t->head & SUB_SEEN) return;
  t->head |= SUB_SEEN;

  bool is_ptr = (vm_obj_t_e)o->head.d.obj_t == VM_OBJ_PTR;
  uint16_t items = vm_obj_get_items_cnt(o);
  if (is_ptr) {
    vm_obj_h* children = (vm_obj_h*)o->payload;
    /* Inserting never moves an entry (only the end-of-pass sweep does), so t
       stays valid while the children are added. */
    for (uint16_t i = 0; i < items; i++) walk(children[i], (uint8_t)(depth + 1u));
  }

  bool resend = is_new;

  /* Heap objects are unknown to the app until described; program objects it
     uploaded itself. */
  if (t->id & VM_OBJ_ID_DYN_BIT) {
    uint16_t head = head_hash(o);
    if (resend || head != (t->head & SUB_HEAD_HASH)) {
      t->head = (uint16_t)(head | SUB_SEEN);
      emit_describe(t, o);
      resend = true; /* a re-described object is sent in full */
    }
  }

  if (resend || vm_obj_changed_since(o, t->from)) {
    t->from = g_vm_pass;
    emit_value(t, o);
  }
}

/**
 * @brief Takes over the list staged by vm_sub_subscribe().
 *
 * Every object is sent in full at the next sample (the table starts empty).
 */
static void take_pending(void) {
  bool pending = false;
  {
    U_CRITICAL_GUARD(&s_mux);
    pending = s_list.pending;
    if (pending) {
      memcpy(s_list.subscribed_ids, s_list.pending_ids, (size_t)s_list.pending_count * sizeof(uint16_t));
      s_list.sub_count = s_list.pending_count;
      s_list.subscriber = s_list.by;
      s_list.pending = false;
    }
  }
  if (pending) track_clear();
}

/**
 * @brief Samples the subscribed objects and sends the changes.
 *
 * Nothing is sampled with nobody to send to: the table keeps what was last sent.
 */
static void sample(void) {
  if (s_list.sub_count == 0) return;
  s_frames.to = 0;
  const subscriber_t* by = &s_list.subscriber;
  const bool reachable = by->has_session ? sys_session_find(by->peer, MODULE_ID_VM, &s_frames.to)
                                         : data_matrix_linked(&s_port);
  if (!reachable) return;

  frame_init(&s_frames.desc, VM_OP_ADD_OBJECTS);
  frame_init(&s_frames.value, VM_OP_DATA);
  for (uint16_t i = 0; i < s_list.sub_count; i++) {
    walk(vm_obj_lookup_by_id(s_list.subscribed_ids[i]), 0);
  }
  flush_values();
  track_sweep();
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

err_h vm_sub_init(void) {
  ERR_TRY(data_matrix_register(&s_port));
  ERR_TRY(vm_exec_add_hooks((vm_exec_hooks_t){.sample = vm_sub_scan}));
  return NULL;
}

err_h vm_sub_subscribe(uint8_t subscriber, const uint16_t* ids, uint16_t count) {
  ERR_CHECK_RANGE(count, 0, CONFIG_VM_SUB_MAX_SUBSCRIBERS);
  if (count) ERR_CHECK(ids != NULL, ERR_NULL_PTR);

  data_matrix_port_id_t port;
  const bool has_session = subscriber != CMD_SRC_NONE && sys_session_find(subscriber, MODULE_ID_VM, &port);
  bool others = false;
  {
    U_CRITICAL_GUARD(&s_mux);
    others = count == 0 && s_list.by.peer != subscriber;  // it clears its own list only
    if (!others) {
      if (count) memcpy(s_list.pending_ids, ids, (size_t)count * sizeof(uint16_t));
      s_list.pending_count = count;
      s_list.by = (subscriber_t){.peer = subscriber, .has_session = has_session};
      s_list.pending = true;
    }
  }
  if (others) return NULL;
  ESP_LOGD(TAG, "subscribed to %u objects", (unsigned)count);

  /* A running program sends the snapshot after its next pass. A stopped one
     has no next pass, so it is sent now, under the program barrier (which is
     only taken while stopped: it would cancel a running or frozen pass). */
  if (vm_exec_mode() != VM_RUN_STOPPED) return NULL;
  vm_run_mode_e previous;
  ERR_TRY(vm_exec_program_lock(&previous));
  vm_obj_pass_close();  // as a pass's sample does: what is written after it is new
  vm_sub_scan();
  vm_exec_program_unlock(previous);
  return NULL;
}

void vm_sub_scan(void) {
  take_pending();
  sample();
}

void vm_sub_reset(void) {
  {
    U_CRITICAL_GUARD(&s_mux);
    s_list.pending = false;
    s_list.pending_count = 0;
    s_list.by = (subscriber_t){.peer = CMD_SRC_NONE};
    s_list.sub_count = 0;
  }
  track_clear();
  ESP_LOGD(TAG, "subscriptions cleared");
}

uint16_t vm_sub_count(void) {
  return s_list.sub_count;
}

const uint16_t* vm_sub_get_ids(uint16_t* out_count) {
  if (out_count) *out_count = s_list.sub_count;
  return s_list.subscribed_ids;
}
