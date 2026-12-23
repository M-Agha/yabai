// A space focus must report what the payload answered, not that the socket took the bytes.
// A payload that answers but cannot switch (patterns a Dock update broke) has to read as a
// failure, or space_manager_focus_space never takes its gesture fallback.
//
// A fake payload on a socket of its own answers the handshakes and one request per call; the real
// scripting-addition socket is never touched.
#define TEST_SA_NO_REPLY -1

struct test_sa_payload
{
    int sockfd;
    int reply;
    uint32_t attrib;
    int handshakes;
    char opcode;
    uint64_t sid;
};

static void *test_sa_payload_serve(void *context)
{
    struct test_sa_payload *payload = context;

    int sockfd;
    int16_t length;
    char message[SA_SOCKET_BUFF_LEN];

next:
    sockfd = accept(payload->sockfd, NULL, 0);
    if (sockfd == -1) return NULL;

    // The empty connection that ends a request at its handshake: no answer goes to it.
    length = 0;
    if (read(sockfd, &length, sizeof(length)) != sizeof(length)) {
        close(sockfd);
        return NULL;
    }

    if (length > 0 && length <= SA_SOCKET_BUFF_LEN) {
        int bytes_read = 0;
        while (bytes_read < length) {
            int cur_read = read(sockfd, message+bytes_read, length-bytes_read);
            if (cur_read <= 0) break;
            bytes_read += cur_read;
        }

        if (bytes_read == length && message[0] == SA_OPCODE_HANDSHAKE) {
            char rsp[sizeof(OSAX_VERSION) + sizeof(uint32_t)];
            memcpy(rsp, OSAX_VERSION, sizeof(OSAX_VERSION));
            memcpy(rsp + sizeof(OSAX_VERSION), &payload->attrib, sizeof(uint32_t));
            send(sockfd, rsp, sizeof(rsp), 0);
            ++payload->handshakes;
            close(sockfd);
            goto next;
        }

        if (bytes_read == length && length > (int16_t) sizeof(uint64_t)) {
            payload->opcode = message[0];
            memcpy(&payload->sid, message+1, sizeof(uint64_t));
        }
    }

    if (payload->reply != TEST_SA_NO_REPLY) {
        char result = payload->reply;
        send(sockfd, &result, 1, 0);
    }

    shutdown(sockfd, SHUT_RDWR);
    close(sockfd);
    return NULL;
}

// Sends one request through the real client code to a fake payload that answers with reply, and
// with attrib to a handshake.
static bool test_sa_request(bool (*request)(uint64_t), uint64_t sid, int reply, uint32_t attrib, struct test_sa_payload *payload)
{
    char socket_file[MAXLEN];
    snprintf(socket_file, sizeof(socket_file), "/tmp/yabai-test-sa_%d.socket", getpid());
    unlink(socket_file);

    memset(payload, 0, sizeof(struct test_sa_payload));
    payload->reply = reply;
    payload->attrib = attrib;

    struct sockaddr_un socket_address = { .sun_family = AF_UNIX };
    snprintf(socket_address.sun_path, sizeof(socket_address.sun_path), "%s", socket_file);

    if (!socket_open(&payload->sockfd)) return false;
    if (bind(payload->sockfd, (struct sockaddr *) &socket_address, sizeof(socket_address)) == -1 || listen(payload->sockfd, 1) == -1) {
        close(payload->sockfd);
        return false;
    }

    char sa_socket_file[MAXLEN];
    memcpy(sa_socket_file, g_sa_socket_file, MAXLEN);
    snprintf(g_sa_socket_file, MAXLEN, "%s", socket_file);

    pthread_t thread;
    pthread_create(&thread, NULL, test_sa_payload_serve, payload);
    bool result = request(sid);

    // A request that ends at the handshake leaves the fake payload waiting: an empty connection ends it.
    int sockfd;
    if (socket_open(&sockfd)) {
        socket_connect(sockfd, socket_file);
        socket_close(sockfd);
    }
    pthread_join(thread, NULL);

    memcpy(g_sa_socket_file, sa_socket_file, MAXLEN);
    close(payload->sockfd);
    unlink(socket_file);
    return result;
}

TEST_FUNC(sa_space_focus_reports_payload_result,
{
    struct test_sa_payload payload;

    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, 1, 0, &payload), true);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);
    TEST_CHECK(payload.sid == 0x1234, true);

    // The gap this closes: a payload that answers but could not switch. The opcode check
    // proves the request reached the fake payload, so false is its answer and not a setup failure.
    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, 0, 0, &payload), false);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);

    // A payload older than 2.1.32 sends no result byte.
    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, TEST_SA_NO_REPLY, 0, &payload), false);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);
});

TEST_FUNC(sa_other_requests_need_no_result,
{
    struct test_sa_payload payload;

    TEST_CHECK(test_sa_request(scripting_addition_create_space, 0x1234, TEST_SA_NO_REPLY, 0, &payload), true);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_CREATE);
});

// Two desktops of the main display, read and never changed: the fake payload moves nothing.
static uint64_t g_test_sa_anchor_sid;

static bool test_sa_two_user_spaces(uint64_t *a, uint64_t *b)
{
    if (!g_temp_storage.size) ts_init(MEGABYTES(8));
    if (!g_window_manager.application.capacity) window_manager_init(&g_window_manager);
    g_connection = SLSMainConnectionID();

    int count = 0;
    uint64_t *list = display_space_list(display_manager_main_display_id(), &count);
    *a = *b = 0;
    for (int i = 0; list && i < count; ++i) {
        if (!space_is_user(list[i])) continue;
        if (!*a) *a = list[i]; else if (!*b) *b = list[i];
    }
    return *a && *b;
}

static uint8_t test_sa_move_opcode(void) { return scripting_addition_moves_space_by_display_index() ? SA_OPCODE_SPACE_MOVE_TO_INDEX : SA_OPCODE_SPACE_MOVE; }
static bool test_sa_move_space_after_space(uint64_t sid) { return scripting_addition_move_space_after_space(sid, g_test_sa_anchor_sid, false); }
static bool test_sa_move_space_to_display(uint64_t sid) { return scripting_addition_move_space_to_display(sid, g_test_sa_anchor_sid, 0, false); }

static bool (*g_test_sa_move_requests[2])(uint64_t) = { test_sa_move_space_after_space, test_sa_move_space_to_display };

// From macOS 27.2 the payload of 2.1.32 finds no way to move a space: it does nothing when asked and
// answers nothing either way, so `space --move`, `--swap` and `--display` read as done.
TEST_FUNC(sa_space_move_needs_a_payload_that_can_move,
{
    struct test_sa_payload payload;
    uint64_t other_sid;
    bool ready = test_sa_two_user_spaces(&g_test_sa_anchor_sid, &other_sid);
    TEST_CHECK(ready, true);

    // 27.2 has no picture manager, so the move bit alone says the payload can move a space there.
    uint32_t can_move = scripting_addition_moves_space_by_display_index()
                      ? OSAX_ATTRIB_MOV_SPACE
                      : OSAX_ATTRIB_DOCK_SPACES | OSAX_ATTRIB_DPPM | OSAX_ATTRIB_MOV_SPACE;

    for (int i = 0; ready && i < array_count(g_test_sa_move_requests); ++i) {
        TEST_CHECK(test_sa_request(g_test_sa_move_requests[i], 0x1234, TEST_SA_NO_REPLY, can_move, &payload), true);
        TEST_CHECK(payload.opcode, test_sa_move_opcode());
        TEST_CHECK(payload.sid == 0x1234, true);

        // What the payload of 2.1.32 answers on macOS 27.2. The handshake count proves the request reached
        // the fake payload, so false is its answer and not a setup failure.
        TEST_CHECK(test_sa_request(g_test_sa_move_requests[i], 0x1234, TEST_SA_NO_REPLY, 0x4d, &payload), false);
        TEST_CHECK(payload.handshakes, 1);
        TEST_CHECK(payload.opcode, 0);
    }
});

// A display's spaces in order; 99 is a full-screen one.
static uint64_t g_test_sa_display_spaces[5] = { 11, 12, 13, 99, 14 };

// The index the payload is sent: 0-based over every space of the display, the moved one left out.
TEST_FUNC(sa_space_move_index_puts_the_space_after_its_anchor,
{
    uint64_t *list = g_test_sa_display_spaces;

    TEST_CHECK(scripting_addition_space_index_after(list, 5, 11, 13), 2);
    TEST_CHECK(scripting_addition_space_index_after(list, 5, 14, 11), 1);
    TEST_CHECK(scripting_addition_space_index_after(list, 5, 12, 14), 4);

    // A full-screen space (99) counts.
    TEST_CHECK(scripting_addition_space_index_after(list, 5, 11, 99), 3);

    // From another display, so not in the list: right after the anchor, nothing left out.
    TEST_CHECK(scripting_addition_space_index_after(list, 5, 42, 12), 2);

    // No anchor on the display: the end.
    TEST_CHECK(scripting_addition_space_index_after(list, 5, 11, 7), 4);
});

// The payload reports the move bit from 27.2 only when it found SLSMoveManagedSpaceToDisplayIndex, and
// below 27.2 only when it found the Dock's own routine.
TEST_FUNC(sa_payload_can_move_a_space_only_with_its_function,
{
    TEST_CHECK(osax_can_move_space(true, true, false), true);
    TEST_CHECK(osax_can_move_space(true, false, false), false);
    TEST_CHECK(osax_can_move_space(true, false, true), false);
    TEST_CHECK(osax_can_move_space(false, false, true), true);
    TEST_CHECK(osax_can_move_space(false, true, false), false);
});

static enum space_op_error g_test_sa_move_result;
static bool test_sa_move_two_spaces(uint64_t sid)
{
    g_test_sa_move_result = space_manager_move_space_to_space(sid, g_test_sa_anchor_sid);
    return g_test_sa_move_result == SPACE_OP_ERROR_SUCCESS;
}

// A payload that can move a space and answers, while the desktop stays where it was (#36).
TEST_FUNC(sa_space_move_that_did_not_happen_fails,
{
    struct test_sa_payload payload;
    uint64_t acting_sid;
    bool ready = test_sa_two_user_spaces(&acting_sid, &g_test_sa_anchor_sid);
    TEST_CHECK(ready, true);

    if (ready) {
        uint32_t attrib = OSAX_ATTRIB_DOCK_SPACES | OSAX_ATTRIB_DPPM | OSAX_ATTRIB_MOV_SPACE;
        TEST_CHECK(test_sa_request(test_sa_move_two_spaces, acting_sid, TEST_SA_NO_REPLY, attrib, &payload), false);
        TEST_CHECK(payload.opcode, test_sa_move_opcode());
        TEST_CHECK(g_test_sa_move_result, SPACE_OP_ERROR_NOT_MOVED);
    }
});

static bool test_sa_swap_two_spaces(uint64_t sid)
{
    g_test_sa_move_result = space_manager_swap_space_with_space(sid, g_test_sa_anchor_sid);
    return g_test_sa_move_result == SPACE_OP_ERROR_SUCCESS;
}

// The same for a swap of the first two desktops, one move to the payload.
TEST_FUNC(sa_space_swap_that_did_not_happen_fails,
{
    struct test_sa_payload payload;
    uint64_t acting_sid;
    bool ready = test_sa_two_user_spaces(&acting_sid, &g_test_sa_anchor_sid);
    TEST_CHECK(ready, true);

    if (ready) {
        uint32_t attrib = OSAX_ATTRIB_DOCK_SPACES | OSAX_ATTRIB_DPPM | OSAX_ATTRIB_MOV_SPACE;
        TEST_CHECK(test_sa_request(test_sa_swap_two_spaces, acting_sid, TEST_SA_NO_REPLY, attrib, &payload), false);
        TEST_CHECK(payload.opcode, test_sa_move_opcode());
        TEST_CHECK(g_test_sa_move_result, SPACE_OP_ERROR_NOT_MOVED);
    }
});

static uint32_t g_test_sa_other_did;
static bool test_sa_send_space_to_display(uint64_t sid)
{
    g_test_sa_move_result = space_manager_move_space_to_display(&g_space_manager, sid, g_test_sa_other_did);
    return g_test_sa_move_result == SPACE_OP_ERROR_SUCCESS;
}

// The same for `space --display`. It needs a second display; with one it says so and checks nothing.
TEST_FUNC(sa_space_sent_to_a_display_that_did_not_get_it_fails,
{
    struct test_sa_payload payload;
    uint64_t sid;
    uint64_t other_sid;
    bool ready = test_sa_two_user_spaces(&sid, &other_sid);
    TEST_CHECK(ready, true);

    int display_count = 0;
    uint32_t *display_list = display_manager_active_display_list(&display_count);
    g_test_sa_other_did = 0;
    for (int i = 0; display_list && i < display_count; ++i) {
        if (display_list[i] != display_manager_main_display_id()) g_test_sa_other_did = display_list[i];
    }

    if (ready && !g_test_sa_other_did) printf("                   %s needs a second display: not checked\n", test_name);
    if (ready && g_test_sa_other_did) {
        g_test_sa_anchor_sid = display_space_id(g_test_sa_other_did);
        uint32_t attrib = OSAX_ATTRIB_DOCK_SPACES | OSAX_ATTRIB_DPPM | OSAX_ATTRIB_MOV_SPACE;
        TEST_CHECK(test_sa_request(test_sa_send_space_to_display, sid, TEST_SA_NO_REPLY, attrib, &payload), false);
        TEST_CHECK(payload.opcode, test_sa_move_opcode());
        TEST_CHECK(g_test_sa_move_result, SPACE_OP_ERROR_NOT_MOVED);
    }
});

// The order of what the payload does for a move on macOS 27.2: m the move, c the call that waits, r the refresh.
static char g_test_sa_steps[8];
static void test_sa_step(char step) { size_t n = strlen(g_test_sa_steps); if (n < sizeof(g_test_sa_steps) - 1) g_test_sa_steps[n] = step; }

@interface test_dock_spaces : NSObject
@property BOOL switching;
@property int refreshes;
@end

@implementation test_dock_spaces
- (BOOL)anySwitchingOccurring { return self.switching; }
- (void)refreshSpacesIfNeeded { ++self.refreshes; test_sa_step('r'); }
@end

static CGError test_sa_move_to_index(int cid, uint64_t sid, CFStringRef display_uuid, uint32_t index) { test_sa_step('m'); return kCGErrorSuccess; }
static CFStringRef test_sa_copy_display(int cid, uint64_t sid) { test_sa_step('c'); return CFStringCreateCopy(NULL, CFSTR("display")); }

// The Dock reads its list of spaces again after the move, and only through the selector, while no switch is under way.
TEST_FUNC(sa_dock_list_is_read_again_only_through_its_selector,
{
    test_dock_spaces *spaces = [[test_dock_spaces alloc] init];
    NSObject *other = [[NSObject alloc] init];

    TEST_CHECK(osax_refresh_dock_spaces(nil), false);
    TEST_CHECK(osax_refresh_dock_spaces(other), false);

    spaces.switching = YES;
    TEST_CHECK(osax_refresh_dock_spaces(spaces), false);
    TEST_CHECK(spaces.refreshes, 0);

    spaces.switching = NO;
    TEST_CHECK(osax_refresh_dock_spaces(spaces), true);
    TEST_CHECK(spaces.refreshes, 1);

    [spaces release];
    [other release];
});

// Once per move, after the call that waits for the server to have handled it.
TEST_FUNC(sa_dock_list_is_read_again_once_after_the_move_is_applied,
{
    test_dock_spaces *spaces = [[test_dock_spaces alloc] init];
    memset(g_test_sa_steps, 0, sizeof(g_test_sa_steps));

    osax_move_space_to_display_index(0, 0x1234, CFSTR("display"), 2, spaces, test_sa_move_to_index, test_sa_copy_display, ^(void (^block)(void)) { block(); });
    TEST_CHECK(strcmp(g_test_sa_steps, "mcr"), 0);
    TEST_CHECK(spaces.refreshes, 1);

    [spaces release];
});
