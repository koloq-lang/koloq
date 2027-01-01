# 20. Native Functions and System Calls

## 20.1 Native functions

Native functions are built into the VM: input and output, mathematics, files, networking,
cryptography, reflection and more. A unit declares each native it calls:

```kqa
.extern native io_println fn
.extern native convert_to_radix fn
```

and calls it with `calln d, name, n` ([14.3](14-calls.md#143-calln)):

```kqa
        mov   r2, n                 ; an int64
        mov   r3, 10                ; the radix
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1       ; the result is untyped
        calln r4, io_println, 1
```

- The arguments are in `d+1 … d+n`, by value; a struct or a tuple takes its tag and payload
  slots. The native reads exactly `n` arguments.
- The result lands in `d`, untyped for the assembler: read it with a modifier. A native
  without a result leaves `d` as it was.
- An unknown name is refused when it is declared (`KQA-E208`); `calln` of a name not
  declared `.extern native` is refused too.

## 20.2 Commonly used natives

| Native | Arguments | Result |
|---|---|---|
| `io_print` | a `string` | none: writes it to the standard output |
| `io_println` | a `string` | none: writes it and a line feed |
| `io_eprint`, `io_eprintln` | a `string` | none: the same on the standard error |
| `io_read_line` | none | a `string`: a line of the standard input |
| `convert_to_radix` | an `int64`, a radix | a `string`: the integer written in that base |
| `math_sqrt` | a `float64` | a `float64` |
| `sys_time` | none | an `int64`: the wall-clock time in nanoseconds |
| `dynlib_load` … | see [Chapter 21](21-dynamic-libraries.md) | |
| `ffi_load` … | see [Chapter 22](22-foreign-function-interface.md) | |

The printing natives take a string: convert a number first (`convert_to_radix`).

## 20.3 The catalog

The VM has these natives, grouped by prefix. The standard library's modules wrap them:
their source (`#native(function="…")` declarations) gives each one's parameters.

| Prefix | Natives |
|---|---|
| `math_` | `math_sqrt`, `math_pow`, `math_sin`, `math_cos`, `math_tan`, `math_asin`, `math_acos`, `math_atan`, `math_atan2`, `math_exp`, `math_log`, `math_log10`, `math_floor`, `math_ceil`, `math_round`, `math_cbrt`, `math_hypot`, `math_log2`, `math_trunc`, `math_inf`, `math_nan`, `math_sinh`, `math_cosh`, `math_tanh`, `math_asinh`, `math_acosh`, `math_atanh`, `math_fmod`, `math_remainder`, `math_copysign`, `math_gamma`, `math_erf`, `math_expm1`, `math_log1p`, `math_float64_bits`, `math_float64_from_bits`, `math_float32_bits`, `math_float32_from_bits` |
| `io_` | `io_print`, `io_println`, `io_read_line`, `io_format_str`, `io_eprint`, `io_eprintln`, `io_read_char`, `io_flush`, `io_file_open`, `io_file_read`, `io_file_write`, `io_file_flush`, `io_file_close`, `io_read_bytes`, `io_write_bytes`, `io_file_write_bytes`, `io_file_read_bytes`, `io_stdin_read`, `io_redirect_output`, `io_restore_output`, `io_file_is_open`, `io_file_read_at`, `io_file_write_at`, `io_file_sync`, `io_dir_sync` |
| `sys_` | `sys_time`, `sys_sleep`, `sys_monotonic`, `sys_utc_offset`, `sys_cpu_count`, `sys_total_memory`, `sys_available_memory`, `sys_disk_total`, `sys_disk_free`, `sys_disk_used`, `sys_user_name`, `sys_user_id`, `sys_home_dir`, `sys_hostname`, `sys_process_id`, `sys_page_size`, `sys_load_average`, `sys_cpu_times`, `sys_net_counters_all` |
| `actor_` | `actor_await_all`, `actor_await_any`, `actor_await_all_timeout`, `actor_await_any_timeout`, `actor_stop`, `actor_schedule_timer_delayed`, `actor_schedule_at`, `actor_watch`, `actor_unwatch`, `actor_find`, `actor_reply_to`, `actor_mask_new`, `actor_mask_next_spawn`, `actor_mask_classes` (the compiler writes it after the `actor_call_async` of a reply call, `async a.m(x) replyto self.k`: the future, the method word and its type as an actor call names a method, the `within` milliseconds or the least `int64` for none) |
| `root_` | `root_map_require`, `root_map_create`, `root_map_destroy`, `root_map_put`, `root_map_get`, `root_map_contains`, `root_map_remove`, `root_map_size`, `root_map_clear`, `root_map_keys`, `root_map_get_require`, `root_equals`, `root_array_index_of`, `root_type_cast_failed`, `root_string_bound_failed`, `root_exception_to_string`, `root_enum_cast_failed`, `root_array_extend`, `root_array_resize` |
| `convert_` | `convert_can_parse_int`, `convert_parse_int`, `convert_can_parse_uint`, `convert_parse_uint`, `convert_can_parse_float`, `convert_parse_float`, `convert_to_radix`, `convert_parse_bool` |
| `text_` | `text_byte_len`, `text_title_case`, `text_capitalize`, `text_swap_case`, `text_encode_utf8`, `text_decode_utf8`, `text_is_valid_utf8`, `text_join`, `text_repeat`, `text_find`, `text_trim`, `text_buf_new`, `text_buf_append`, `text_buf_build` |
| `random_` | `random_seed`, `random_next` |
| `os_` | `os_args`, `os_get_env`, `os_set_env`, `os_env_keys`, `os_platform`, `os_exit`, `os_has_env`, `os_error` |
| `fs_` | `fs_exists`, `fs_metadata`, `fs_remove`, `fs_rename`, `fs_copy`, `fs_mkdir`, `fs_rmdir`, `fs_list_dir`, `fs_symlink`, `fs_read_link`, `fs_cwd`, `fs_chdir`, `fs_is_file`, `fs_is_dir`, `fs_is_symlink`, `fs_temp_dir`, `fs_mkstemp`, `fs_mkdtemp`, `fs_watch_open`, `fs_watch_poll`, `fs_watch_close`, `fs_watch_is_open`, `fs_lock`, `fs_unlock`, `fs_mkdir_mode`, `fs_replace`, `fs_is_executable`, `fs_mode`, `fs_set_mode`, `fs_is_private` |
| `hash_` | `hash_xx64`, `hash_fnv1a`, `hash_crc32`, `hash_crc64`, `hash_adler32` |
| `rtti_` | `rtti_type_of`, `rtti_type_by_name`, `rtti_name`, `rtti_kind`, `rtti_size`, `rtti_has_parent`, `rtti_parent`, `rtti_is_derived_from`, `rtti_field_count`, `rtti_field_name`, `rtti_field_type_id`, `rtti_field_offset`, `rtti_field_visibility`, `rtti_method_count`, `rtti_method_name`, `rtti_method_signature`, `rtti_method_is_static`, `rtti_method_is_virtual`, `rtti_method_visibility`, `rtti_has_element_type`, `rtti_element_type`, `rtti_stack_trace`, `rtti_build_fields`, `rtti_build_methods`, `rtti_align_of` |
| `gc_` | `gc_collect`, `gc_collect_gen`, `gc_compact`, `gc_stats`, `gc_enable`, `gc_disable`, `gc_is_enabled`, `gc_set_young_threshold` |
| `net_` | `net_resolve`, `net_socket_create`, `net_socket_bind`, `net_socket_listen`, `net_socket_accept`, `net_socket_connect`, `net_socket_send`, `net_socket_recv`, `net_socket_setopt`, `net_socket_close`, `net_socket_set_blocking`, `net_socket_set_timeout`, `net_socket_recv_failed`, `net_socket_sendto`, `net_socket_recvfrom`, `net_socket_recvfrom_ip`, `net_socket_recvfrom_port`, `net_socket_local_port`, `net_socket_peer_identity`, `net_socket_set_inheritable`, `net_socket_handle_text`, `net_socket_from_text`, `net_socket_send_socket`, `net_socket_recv_socket`, `net_socket_family`, `net_socket_io_state` |
| `crypto_` | `crypto_sha256`, `crypto_sha512`, `crypto_hmac`, `crypto_random_bytes`, `crypto_hash_init`, `crypto_hash_update`, `crypto_hash_finish`, `crypto_sha3_256`, `crypto_blake3`, `crypto_ct_eq`, `crypto_sha1`, `crypto_random_int`, `crypto_hash_bind` (a Hasher registered with the collector's finalisers), `crypto_kdf_argon2id`, `crypto_kdf_pbkdf2`, `crypto_kdf_scrypt`, `crypto_kdf_hkdf`, `crypto_cipher_aead_seal`, `crypto_cipher_aead_open`, `crypto_sign_ed25519_keypair`, `crypto_sign_ed25519_pubkey`, `crypto_sign_ed25519_sign`, `crypto_sign_ed25519_verify`, `crypto_sign_x25519_keypair`, `crypto_sign_x25519_pubkey`, `crypto_sign_x25519_exchange`, `crypto_pkey_rsa_generate`, `crypto_pkey_ec_generate`, `crypto_pkey_public_from_private`, `crypto_pkey_inspect`, `crypto_pkey_rsa_sign`, `crypto_pkey_rsa_verify`, `crypto_pkey_ec_sign`, `crypto_pkey_ec_verify`, `crypto_pkey_ecdh`, `crypto_x509_parse`, `crypto_x509_to_der`, `crypto_x509_public_key`, `crypto_x509_check_issued`, `crypto_x509_issue`, `crypto_x509_request`, `crypto_x509_issue_from_request`, `crypto_x509_verify_chain`, `crypto_x509_ed25519_private`, `crypto_x509_ed25519_public`, `crypto_x509_revocation_list` |
| `proc_` | `proc_start`, `proc_wait`, `proc_kill`, `proc_pipe_read`, `proc_pipe_write`, `proc_pipe_close`, `proc_try_wait`, `proc_pid`, `proc_signal`, `proc_communicate`, `proc_take_output`, `proc_pipe_ready`, `proc_communicate_timeout` |
| `signal_` | `signal_notify`, `signal_reset`, `signal_raise`, `signal_ignore`, `signal_interrupt` |
| `dynlib_` | `dynlib_load`, `dynlib_is_loaded`, `dynlib_name`, `dynlib_path`, `dynlib_exports`, `dynlib_has`, `dynlib_type_by_name`, `dynlib_unload` |
| `regex_` | `regex_compile`, `regex_match`, `regex_find`, `regex_replace`, `regex_split`, `regex_free`, `regex_group_count`, `regex_group_index` |
| `compress_` | `compress_gzip`, `compress_gunzip`, `compress_deflate`, `compress_inflate`, `compress_zlib_deflate`, `compress_zlib_inflate`, `compress_read_file`, `compress_write_file`, `compress_inflater_new`, `compress_inflater_inflate`, `compress_inflater_state`, `compress_inflater_free` |
| `reflect_` | `reflect_box`, `reflect_unbox`, `reflect_to_string`, `reflect_get_field`, `reflect_set_field`, `reflect_has_field`, `reflect_invoke`, `reflect_invoke_void`, `reflect_has_method`, `reflect_call`, `reflect_call_void`, `reflect_has_function`, `reflect_get_global`, `reflect_set_global`, `reflect_create`, `reflect_global_type_by_name` |
| `serialize_` | `serialize_encode`, `serialize_decode`, `serialize_peek_type_name`, `serialize_image_capture`, `serialize_image_new_bytes`, `serialize_image_restore`, `serialize_image_stack_report`, `serialize_last_refusal`, `serialize_image_capture_actor`, `serialize_image_spawn` |
| `log_` | `log_host_attached`, `log_host_take` |
| `resource_` | `resource_host_attached`, `resource_host_stat`, `resource_host_read`, `resource_host_list` |
| `ffi_` | `ffi_load`, `ffi_is_available`, `ffi_close`, `ffi_has`, `ffi_symbol`, `ffi_call`, `ffi_marshal_struct`, `ffi_unmarshal_struct`, `ffi_marshal_array`, `ffi_unmarshal_array`, `ffi_callback`, `ffi_read_bytes`, `ffi_to_address`, `ffi_from_address` |
| `tz_` | `tz_load`, `tz_offset_at`, `tz_data_status`, `tz_local_name` |
| `term_` | `term_is_atty`, `term_get_size`, `term_is_utf8`, `term_char_width`, `term_raw_enter`, `term_raw_exit`, `term_read_raw` |
| `tls_` | `tls_context_create`, `tls_context_set_verify`, `tls_context_load_ca`, `tls_context_load_cert`, `tls_context_set_alpn`, `tls_context_set_ciphers`, `tls_wrap_socket`, `tls_handshake`, `tls_send`, `tls_recv`, `tls_get_peer_cert`, `tls_get_alpn`, `tls_get_cipher`, `tls_get_version`, `tls_shutdown`, `tls_close`, `tls_recv_failed`, `tls_context_set_min_version`, `tls_context_create_without_roots`, `tls_context_add_anchors_pem`, `tls_context_use_pem`, `tls_get_peer_cert_der`, `tls_io_state`, `tls_recv_text`, `tls_context_add_crl`, `tls_context_set_crl_check`, `tls_verify_error` |
| `unicode_` | `unicode_normalize`, `unicode_is_normalized`, `unicode_code_points`, `unicode_category`, `unicode_combining_class`, `unicode_name`, `unicode_lookup`, `unicode_decimal_value`, `unicode_version`, `unicode_grapheme_lengths`, `unicode_grapheme_width`, `unicode_names_status`, `unicode_to_upper`, `unicode_to_lower` |

*The `reflect_` and `ffi_` natives return objects of classes of the standard library*:
`lang_reflect_Any` (`_addr : uint64`, `_type_id : uint64`) of the module `lang.reflect`, and
`lang_ffi_CValue` of `lang.ffi`. The VM finds the class in the program's types, so a
program that calls these natives links the library that defines them, `lang` (with the
libraries it uses, `stdext` and `root`); without it, the first call stops the program
with "link the lang library". The program names the class as an external type and reads
its fields by name ([15.2](15-objects-and-fields.md)):

```kqa
.extern native reflect_get_global fn
.extern lang_reflect_Any type
...
        mov    r2, "counter"
        calln  r1, reflect_get_global, 1
        mov    r3, (lang_reflect_Any) r1
        mov    (uint64) r4, [r3._addr]
        mov    (uint64) r5, [r3._type_id]
```

```bash
kql app.kqo -o app.kqx -l $KOLOQ_STD_LIB --libs base --libs actor --libs lang --libs stdext --libs root
```

*The `reflect_` natives do not throw when the name they look up resolves to nothing* (a
function, a method, a field, a global): they return an `Any` whose address field is
`0xFFFFFFFFFFFFFFFF` (`reflect_call_void` and `reflect_invoke_void` return `false`). The
`lang.reflect` module turns that into `ReflectException`; KQA code that calls a `reflect_`
native directly checks the address itself.

## 20.4 System calls

`syscall` calls a service of the VM itself: the garbage collector, diagnostics, the actor
registry.

| Form | Function | Arguments | Operation |
|---|---|---|---|
| `syscall d, a, b` | the number in slot `d` | the values in `a` and `b` | `SYSCALL` |
| `syscall d, k, b` | the constant `k`, below 256 | the values in `d` and `b` | `SYSCALLK` |

The result, when the function has one, comes back in `d`. A function number of 256 or more
is written into a slot first (`KQA-E224`). An unknown function is a fault.

## 20.5 The garbage collector (`0x10`)

| First argument | Effect | Result (`int32`) |
|---|---|---|
| 0 | a full collection | the objects collected |
| 1 | a collection of the young generation | the objects collected |
| 2 | a collection of the mature generation | the objects collected |
| 3 | a collection of the old generation | the objects collected |
| 10 | a compaction of the heap | the objects moved |
| 20 | nothing | none |

The second argument is 0.

```kqa
        mov   (int64) r9, 0         ; a full collection
        mov   (int64) r10, 0
        syscall r9, 16, r10         ; 16 = 0x10; the count in r9
```

## 20.6 Actor administration

The functions `0x200` to `0x234` query the actor registry. Their first argument is a name
(a string), an actor reference or an index; their second argument is 0, except for `0x203`, `0x22E`
and `0x234`.

| Function | First argument | Result |
|---|---|---|
| `0x200` | a registered name | the actor's reference, or `0xFFFFFFFFFFFFFFFF` when unknown |
| `0x201` | — | the number of registered actors |
| `0x202` | a name | `true` when an actor is registered under it |
| `0x203` | a name (the second argument: the actor) | `true` when the name was free and is now the actor's |
| `0x204` | a name | `true` when the name was registered and is now free |
| `0x205` | an actor | its class name, `""` when unknown |
| `0x206` | an actor | its registered name, `""` when none |
| `0x207` | an actor | `true` while it is alive |
| `0x208` | an actor | the name of its worker pool |
| `0x210` | a name | its number of restarts, −1 when unknown |
| `0x211` | a name | restarts it now; `true` when done |
| `0x220` | a pool name | its number of workers, −1 when unknown |
| `0x221` | — | the number of actors whose heap is still held |
| `0x222` | a pool name | creates the pool; `true` when done |
| `0x223` | — | the number of worker pools |
| `0x224` | an index | the name of the pool at that index, `""` when out of range |
| `0x225` | an actor | the messages in its mailbox, those waiting for room included; −1 when unknown |
| `0x226` | an actor | the messages its full mailbox dropped; −1 when unknown |
| `0x227` | an actor | stops it as `lang.actor.stop` does; `false` when unknown |
| `0x228` | — | the number of actors spawned so far, the root aside |
| `0x229` | an index | `true` while the actor spawned at that index is alive |
| `0x22A` | an index | the reference of the actor spawned at that index |
| `0x22B` | an actor | the bound of its mailbox, 0 when it has none; −1 when unknown |
| `0x22C` | an actor | the messages waiting for room (`when_full = "wait"`), not yet in its mailbox; −1 when unknown |
| `0x22D` | an actor | when it last began a message, in milliseconds since the Unix epoch on the program's clock; 0 when it never did, −1 when unknown |
| `0x22E` | a class name (the second argument: the bound) | sets the class's mailbox bound in place of its descriptor's `[mailbox] limit`, for the instances spawned from then on; `false` for a bound under 1, for a class already spawned, and for a class without a descriptor (no `runtime/<class>.actor`) |
| `0x230` | an actor | the bytes of the objects in its heap, allocated and not freed yet (their payloads, as `lang.gc`'s statistics count them), read while it runs; −1 when unknown or its heap given back |
| `0x231` | an actor | the size of its heap, its quota; −1 as `0x230` |
| `0x232` | an actor | its timers armed (not the deadlines of its waits); −1 when unknown |
| `0x233` | an actor | the messages it sent that wait in a mailbox, those waiting for room included, counted as it is read; −1 when unknown |
| `0x234` | a class name (the second argument: milliseconds) | sets the longest a message of the class may run, from its start, for the instances spawned from then on: past it, a watchdog has the message faulted where the VM tests an interruption -- a call, a backward jump, the loop of a long native (`regex`, `compress`, `hash`, the digests of `crypto`, `serialize`) --, a fault no handler catches, which the actor's supervision meets as any other (`the message ran past its longest (<n> ms)`); `false` under 1 ms and for a class already spawned |

## 20.7 Diagnostics

| Function | Effect |
|---|---|
| `0xFE` | prints the stack trace of the exception being handled, at most the first argument's number of frames (0: all) |
| `0xFF` | nothing |

## 20.8 An example

```kqa
; syscalls.kqa: a collection, then the number of worker pools
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.text
    .fn show(n : int64)
    .text
        mov   r2, n
        mov   r3, 10
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1
        calln r4, io_println, 1
        ret
    .end

    .fn main()
    .text
        mov   (int64) r9, 0
        mov   (int64) r10, 0
        syscall r9, 16, r10                 ; full collection
        jge   (int32) r9, 0, collected
        halt  r9
    collected:
        mov   (int64) r9, 0x223             ; the number of pools: a slot form
        mov   (int64) r11, 0
        syscall r9, r10, r11
        mov   (int64) r21, (int32) r9
        callk r20, show, 1                  ; the default pool
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
1
```
