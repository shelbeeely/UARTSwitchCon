cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main)
if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "pishock-ota-local")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(OpenSwitchPad) # OTA app identity used by installed PiShock firmware

# The pinned MicroLink build targets boards with more internal RAM. Keep these
# limits local to PiShock; fail configuration if upstream changes the header.
idf_component_get_property(microlink_dir camm2325__microlink COMPONENT_DIR)
set(microlink_header "${microlink_dir}/include/microlink_internal.h")
file(READ "${microlink_header}" microlink_source)
set(microlink_original "${microlink_source}")
function(pishock_microlink_limit name value)
    set(pattern "(^|\n)#define[ \t]+${name}[ \t]+[^\r\n]+")
    if(NOT microlink_source MATCHES "${pattern}")
        message(FATAL_ERROR "MicroLink header is missing ${name}; review PiShock limits")
    endif()
    string(REGEX REPLACE "${pattern}" "\\1#define ${name} ${value}"
        updated "${microlink_source}")
    set(microlink_source "${updated}" PARENT_SCOPE)
endfunction()
pishock_microlink_limit(ML_TASK_NET_IO_STACK 6144)
pishock_microlink_limit(ML_TASK_DERP_TX_STACK 10240)
pishock_microlink_limit(ML_TASK_COORD_STACK 10240)
pishock_microlink_limit(ML_TASK_WG_MGR_STACK 6144)
pishock_microlink_limit(ML_DERP_TX_QUEUE_DEPTH 4)
pishock_microlink_limit(ML_DISCO_RX_QUEUE_DEPTH 4)
pishock_microlink_limit(ML_WG_RX_QUEUE_DEPTH 12)
pishock_microlink_limit(ML_PEER_UPDATE_QUEUE_DEPTH 32)
pishock_microlink_limit(ML_H2_BUFFER_SIZE 12288)
pishock_microlink_limit(ML_JSON_BUFFER_SIZE 24576)
if(NOT microlink_source STREQUAL microlink_original)
    file(WRITE "${microlink_header}" "${microlink_source}")
endif()

# MicroLink returns ESP_FAIL after rolling back a failed task allocation.
# Capture the allocation detail before cleanup changes the heap readings.
set(microlink_impl "${microlink_dir}/src/microlink.c")
file(READ "${microlink_impl}" microlink_impl_source)
if(NOT microlink_impl_source MATCHES "char pishock_microlink_task_error")
    set(task_error_marker [=[            *handles[i] = NULL;]=])
    string(FIND "${microlink_impl_source}" "${task_error_marker}" task_error_offset)
    if(task_error_offset LESS 0)
        message(FATAL_ERROR "MicroLink task creation handler changed; review PiShock diagnostics")
    endif()
    string(REPLACE "${task_error_marker}" [=[            *handles[i] = NULL;
            const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
            snprintf(pishock_microlink_task_error, sizeof(pishock_microlink_task_error),
                     "%s stack %u B, free %u B, largest %u B", tasks[i].name,
                     (unsigned)tasks[i].stack, (unsigned)heap_caps_get_free_size(caps),
                     (unsigned)heap_caps_get_largest_free_block(caps));]=]
        microlink_impl_source "${microlink_impl_source}")
    string(REPLACE "esp_err_t microlink_start(microlink_t *ml) {" [=[char pishock_microlink_task_error[96];
esp_err_t microlink_start(microlink_t *ml) {
    pishock_microlink_task_error[0] = 0;]=]
        microlink_impl_source "${microlink_impl_source}")
    if(NOT microlink_impl_source MATCHES "char pishock_microlink_task_error")
        message(FATAL_ERROR "MicroLink start signature changed; review PiShock diagnostics")
    endif()
    file(WRITE "${microlink_impl}" "${microlink_impl_source}")
endif()

# Allocate larger task stacks first, retaining the original task/handle pairs.
if(NOT microlink_impl_source MATCHES "pishock_task_order")
    set(task_loop [=[    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {]=])
    string(FIND "${microlink_impl_source}" "${task_loop}" task_loop_offset)
    if(task_loop_offset LESS 0)
        message(FATAL_ERROR "MicroLink task loop changed; review PiShock allocation order")
    endif()
    string(REPLACE "${task_loop}" [=[    static const uint8_t pishock_task_order[] = {1, 2, 0, 3};
    _Static_assert(sizeof(pishock_task_order) == sizeof(tasks) / sizeof(tasks[0]),
                   "Review PiShock task order when the MicroLink task table changes");
    for (size_t slot = 0; slot < sizeof(pishock_task_order); slot++) {
        const size_t i = pishock_task_order[slot];]=]
        microlink_impl_source "${microlink_impl_source}")
    file(WRITE "${microlink_impl}" "${microlink_impl_source}")
endif()

# Registration on the PiShock uses internal RAM. Grow the H2 response on
# demand and reuse it for JSON instead of reserving two large buffers up front.
set(microlink_coord "${microlink_dir}/src/ml_coord.c")
file(READ "${microlink_coord}" coord_source)
function(pishock_replace_register old new)
    string(FIND "${coord_source}" "${old}" offset)
    if(offset LESS 0)
        message(FATAL_ERROR "MicroLink registration changed; review PiShock buffer patch")
    endif()
    string(REPLACE "${old}" "${new}" updated "${coord_source}")
    set(coord_source "${updated}" PARENT_SCOPE)
endfunction()
if(NOT coord_source MATCHES "PISHOCK_REGISTER_RESPONSE_LIMIT")
    pishock_replace_register([=[    uint8_t *h2_resp = ml_psram_malloc(16384);
    if (!h2_resp) return -1;
    size_t h2_resp_len = 0;

    uint8_t *resp_buf = ml_psram_malloc(8192);
    if (!resp_buf) { free(h2_resp); return -1; }
    size_t resp_total = 0;

    /* Accumulate Noise frames into H2 buffer.
     * Scan each frame for H2 END_STREAM on stream 1 to break early
     * instead of blocking 60s waiting for more data that won't come. */
    bool got_register_end = false;
    for (int frame_count = 0; frame_count < 10 && !got_register_end; frame_count++) {
        uint8_t *frame_buf = ml_psram_malloc(4096);
        if (!frame_buf) break;

        int frame_len = noise_recv(ml, noise, frame_buf, 4096);
        if (frame_len <= 0) {
            free(frame_buf);
            break;
        }

        ESP_LOGI(TAG, "RegisterResponse Noise frame %d: %d bytes", frame_count, frame_len);

        if (h2_resp_len + frame_len < 16384) {
            memcpy(h2_resp + h2_resp_len, frame_buf, frame_len);
            h2_resp_len += frame_len;
        }
        free(frame_buf);]=] [=[    enum { PISHOCK_REGISTER_RESPONSE_LIMIT = 16384 };
    uint8_t *h2_resp = NULL;
    size_t h2_resp_len = 0;
    size_t resp_total = 0;

    bool got_register_end = false;
    for (int frame_count = 0; frame_count < 10 && !got_register_end; frame_count++) {
        uint8_t *frame_buf = ml_psram_malloc(4096);
        if (!frame_buf) { free(h2_resp); return -1; }
        int frame_len = noise_recv(ml, noise, frame_buf, 4096);
        if (frame_len <= 0) {
            free(frame_buf);
            break;
        }
        if ((size_t)frame_len >= PISHOCK_REGISTER_RESPONSE_LIMIT - h2_resp_len) {
            free(frame_buf);
            free(h2_resp);
            return -1;
        }
        uint8_t *grown = realloc(h2_resp, h2_resp_len + (size_t)frame_len + 1);
        if (!grown) {
            free(frame_buf);
            free(h2_resp);
            return -1;
        }
        h2_resp = grown;
        memcpy(h2_resp + h2_resp_len, frame_buf, (size_t)frame_len);
        h2_resp_len += (size_t)frame_len;
        h2_resp[h2_resp_len] = 0;
        free(frame_buf);]=])
    pishock_replace_register([=[    /* Parse H2 frames from accumulated buffer */
    bool got_end_stream]=] [=[    /* Compact register JSON into the consumed portion of the H2 buffer. */
    uint8_t *resp_buf = h2_resp;
    bool got_end_stream]=])
    pishock_replace_register([=[                    memcpy(resp_buf + resp_total, h2_resp + fpos, f_len);]=] [=[                    memmove(resp_buf + resp_total, h2_resp + fpos, f_len);]=])
    pishock_replace_register([=[    (void)got_end_stream;  /* Currently unused for completion detection (suppress -Wunused-but-set-variable) */
    free(h2_resp);]=] [=[    (void)got_end_stream;]=])
    file(WRITE "${microlink_coord}" "${coord_source}")
endif()
