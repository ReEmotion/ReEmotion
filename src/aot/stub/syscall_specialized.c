/* Scalar HLE calls preserve the invocation-local banks on retained stacks.
 * Banks in the stable shared record are materialized only at normal exits.
 * Blocking adapters publish one sequence word for idle interrupt callbacks. */
struct ReEmotionHleSnapshot {
  struct ReEmotionMemoryViewV1 *view;
  struct ReEmotionMappingStateV1 *mapping;
  struct ReEmotionCop0StateV1 *cop0;
  uint64_t identity, sequence, target;
  uint32_t stage, asid, pc, flags;
};
extern inline uint32_t reemotion_stub_hle_prepare_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionServiceReplyV1 *reply, struct ReEmotionHleSnapshot *saved) {
  __builtin_memset(reply, 0, sizeof(*reply));
  reply->progress = 3;
  if (local->service_sequence == UINT64_MAX)
    return 4;
  saved->view = machine->memory;
  saved->mapping = saved->view->mapping;
  saved->cop0 = machine->cop0;
  if (!saved->mapping)
    return 4;
  saved->identity = saved->mapping->identity;
  saved->stage = saved->mapping->stage;
  saved->asid = saved->cop0 ? saved->cop0->entry_hi & 255 : 0;
  saved->sequence = local->service_sequence++;
  saved->pc = local->pc;
  saved->flags = local->control_flags;
  saved->target = local->captured_target;
  return 0;
}
extern inline uint32_t
reemotion_stub_hle_finish_v1(struct ReEmotionMachineV1 *machine,
                             struct ReEmotionEeContextV1 *local,
                             struct ReEmotionServiceReplyV1 *reply,
                             const struct ReEmotionHleSnapshot *saved,
                             uint32_t action, uint32_t terminal) {
  /* An invalid post-call reply is terminal: accepted kernel effects cannot
   * be undone or retried through the generic transport. */
  if (reply->struct_bytes != REEMOTION_SERVICE_REPLY_BYTES ||
      reply->abi_version != REEMOTION_HLE_DIRECT_REPLY_VERSION ||
      reply->progress > 1 || reply->payload > 1 || reply->result_hi ||
      reply->flags || reply->operation_token || reply->wait_ticks ||
      reply->reserved || (!reply->payload && reply->result_lo) ||
      (reply->payload &&
       reply->result_lo != (uint64_t)(int64_t)(int32_t)reply->result_lo) ||
      action > 5 || action == 1 ||
      (!reply->progress && (reply->payload || action == 0 || action == 5)) ||
      (reply->progress && action != 4 && action != (terminal ? 5u : 0u)) ||
      (terminal && reply->payload)) {
    reply->progress = 3;
    return 4;
  }
  if (reply->payload)
    local->gpr[2] =
        (local->gpr[2] & (~(ReEmotionB128)0 << 64)) | reply->result_lo;
  if (!reply->progress)
    local->service_sequence = saved->sequence;
  else {
    local->pending_operation = 0;
    reemotion_stub_position_v1(
        local, (saved->flags & 1) ? (uint32_t)saved->target : saved->pc + 4,
        (saved->flags & 4) ? 6 : 0, 0, saved->target);
  }
  /* Other fibers may change shared CU bits while this call is suspended.
   * Owner bindings remain per-invocation; only enabled bits follow COP0. */
  if (machine->cop0) {
    const uint32_t status = machine->cop0->status;
    if (local->state_features & REEMOTION_EE_COP1_ACCESS_BOUND)
      local->state_features =
          (local->state_features &
           ~(uint64_t)REEMOTION_EE_COP1_ACCESS_ENABLED) |
          ((status & 0x20000000) ? REEMOTION_EE_COP1_ACCESS_ENABLED : 0);
    if (local->state_features & REEMOTION_EE_COP2_ACCESS_BOUND)
      local->state_features =
          (local->state_features &
           ~(uint64_t)REEMOTION_EE_COP2_ACCESS_ENABLED) |
          ((status & 0x40000000) ? REEMOTION_EE_COP2_ACCESS_ENABLED : 0);
  }
  local->gpr[0] = 0;
  if (machine->memory != saved->view ||
      saved->view->mapping != saved->mapping ||
      saved->mapping->identity != saved->identity ||
      saved->mapping->stage != saved->stage || machine->cop0 != saved->cop0 ||
      (saved->cop0 && (saved->cop0->entry_hi & 255) != saved->asid))
    return 4;
  return action;
}

extern inline uint32_t reemotion_stub_hle_wait_finish_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, struct ReEmotionServiceReplyV1 *reply,
    const struct ReEmotionHleSnapshot *saved, uint32_t action) {
  const uint64_t sequence = shared->service_sequence;
  if (sequence < local->service_sequence) {
    reply->progress = 3;
    return 4;
  }
  const uint32_t callback = sequence != local->service_sequence;
  local->service_sequence = sequence;
  /* A callback may have completed effects before a wait fails. Preserve its
   * sequence even if the outer syscall itself never completes. */
  if (callback && !reply->progress) {
    reply->progress = 3;
    return 4;
  }
  const uint32_t status =
      reemotion_stub_hle_finish_v1(machine, local, reply, saved, action, 0);
  shared->service_sequence = local->service_sequence;
  return status;
}

extern inline uint32_t
reemotion_stub_hle_kexit_v1(struct ReEmotionMachineV1 *machine,
                            struct ReEmotionEeContextV1 *local,
                            struct ReEmotionEeContextV1 *shared,
                            struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_kexit_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 1);
}

extern inline uint32_t
reemotion_stub_hle_create_thread_v1(struct ReEmotionMachineV1 *machine,
                                    struct ReEmotionEeContextV1 *local,
                                    struct ReEmotionEeContextV1 *shared,
                                    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_create_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_delete_thread_v1(struct ReEmotionMachineV1 *machine,
                                    struct ReEmotionEeContextV1 *local,
                                    struct ReEmotionEeContextV1 *shared,
                                    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_delete_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_start_thread_v1(struct ReEmotionMachineV1 *machine,
                                   struct ReEmotionEeContextV1 *local,
                                   struct ReEmotionEeContextV1 *shared,
                                   struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_start_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], (uint32_t)local->gpr[5], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_exit_thread_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_exit_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation, reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 1);
}

extern inline uint32_t reemotion_stub_hle_change_thread_priority_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared,
    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_change_thread_priority_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], (uint32_t)local->gpr[5], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t reemotion_stub_hle_rotate_thread_ready_queue_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared,
    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_rotate_thread_ready_queue_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_get_thread_id_v1(struct ReEmotionMachineV1 *machine,
                                    struct ReEmotionEeContextV1 *local,
                                    struct ReEmotionEeContextV1 *shared,
                                    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_get_thread_id_v1(
      machine->hle, local->context_id, local->lifecycle_generation, reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_sleep_thread_v1(struct ReEmotionMachineV1 *machine,
                                   struct ReEmotionEeContextV1 *local,
                                   struct ReEmotionEeContextV1 *shared,
                                   struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  shared->service_sequence = local->service_sequence;
  const uint32_t action = reemotion_hle_sleep_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation, reply);
  return reemotion_stub_hle_wait_finish_v1(machine, local, shared, reply,
                                           &saved, action);
}

extern inline uint32_t
reemotion_stub_hle_wakeup_thread_v1(struct ReEmotionMachineV1 *machine,
                                    struct ReEmotionEeContextV1 *local,
                                    struct ReEmotionEeContextV1 *shared,
                                    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_wakeup_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t reemotion_stub_hle_cancel_wakeup_thread_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared,
    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_cancel_wakeup_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_setup_thread_v1(struct ReEmotionMachineV1 *machine,
                                   struct ReEmotionEeContextV1 *local,
                                   struct ReEmotionEeContextV1 *shared,
                                   struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_setup_thread_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], (uint32_t)local->gpr[5], (uint32_t)local->gpr[6],
      (uint32_t)local->gpr[7], (uint32_t)local->gpr[8], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_create_sema_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_create_sema_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_delete_sema_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_delete_sema_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_signal_sema_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_signal_sema_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_wait_sema_v1(struct ReEmotionMachineV1 *machine,
                                struct ReEmotionEeContextV1 *local,
                                struct ReEmotionEeContextV1 *shared,
                                struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  shared->service_sequence = local->service_sequence;
  const uint32_t action = reemotion_hle_wait_sema_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_wait_finish_v1(machine, local, shared, reply,
                                           &saved, action);
}

extern inline uint32_t
reemotion_stub_hle_poll_sema_v1(struct ReEmotionMachineV1 *machine,
                                struct ReEmotionEeContextV1 *local,
                                struct ReEmotionEeContextV1 *shared,
                                struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_poll_sema_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_setup_heap_v1(struct ReEmotionMachineV1 *machine,
                                 struct ReEmotionEeContextV1 *local,
                                 struct ReEmotionEeContextV1 *shared,
                                 struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_setup_heap_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], (uint32_t)local->gpr[5], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_end_of_heap_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_end_of_heap_v1(
      machine->hle, local->context_id, local->lifecycle_generation, reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_flush_cache_v1(struct ReEmotionMachineV1 *machine,
                                  struct ReEmotionEeContextV1 *local,
                                  struct ReEmotionEeContextV1 *shared,
                                  struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_flush_cache_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t
reemotion_stub_hle_get_memory_size_v1(struct ReEmotionMachineV1 *machine,
                                      struct ReEmotionEeContextV1 *local,
                                      struct ReEmotionEeContextV1 *shared,
                                      struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_get_memory_size_v1(
      machine->hle, local->context_id, local->lifecycle_generation, reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t reemotion_stub_hle_set_osd_config_param_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared,
    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_set_osd_config_param_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}

extern inline uint32_t reemotion_stub_hle_get_osd_config_param_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared,
    struct ReEmotionServiceReplyV1 *reply) {
  (void)shared;
  struct ReEmotionHleSnapshot saved;
  const uint32_t failed =
      reemotion_stub_hle_prepare_v1(machine, local, reply, &saved);
  if (failed)
    return failed;
  const uint32_t action = reemotion_hle_get_osd_config_param_v1(
      machine->hle, local->context_id, local->lifecycle_generation,
      (uint32_t)local->gpr[4], reply);
  return reemotion_stub_hle_finish_v1(machine, local, reply, &saved, action, 0);
}
