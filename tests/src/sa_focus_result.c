// A space focus must report what the payload answered, not that the socket took the bytes.
// A payload that answers but cannot switch (patterns a Dock update broke) has to read as a
// failure, or space_manager_focus_space never takes its gesture fallback.
//
// A fake payload on a socket of its own answers one request per call; the real
// scripting-addition socket is never touched.
#define TEST_SA_NO_REPLY -1

struct test_sa_payload
{
    int sockfd;
    int reply;
    char opcode;
    uint64_t sid;
};

static void *test_sa_payload_serve(void *context)
{
    struct test_sa_payload *payload = context;

    int sockfd = accept(payload->sockfd, NULL, 0);
    if (sockfd == -1) return NULL;

    int16_t length = 0;
    char message[SA_SOCKET_BUFF_LEN];
    if (read(sockfd, &length, sizeof(length)) == sizeof(length) && length > (int16_t) sizeof(uint64_t)) {
        int bytes_read = 0;
        while (bytes_read < length) {
            int cur_read = read(sockfd, message+bytes_read, length-bytes_read);
            if (cur_read <= 0) break;
            bytes_read += cur_read;
        }

        if (bytes_read == length) {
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

// Sends one request through the real client code to a fake payload that answers with reply.
static bool test_sa_request(bool (*request)(uint64_t), uint64_t sid, int reply, struct test_sa_payload *payload)
{
    char socket_file[MAXLEN];
    snprintf(socket_file, sizeof(socket_file), "/tmp/yabai-test-sa_%d.socket", getpid());
    unlink(socket_file);

    memset(payload, 0, sizeof(struct test_sa_payload));
    payload->reply = reply;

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
    pthread_join(thread, NULL);

    memcpy(g_sa_socket_file, sa_socket_file, MAXLEN);
    close(payload->sockfd);
    unlink(socket_file);
    return result;
}

TEST_FUNC(sa_space_focus_reports_payload_result,
{
    struct test_sa_payload payload;

    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, 1, &payload), true);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);
    TEST_CHECK(payload.sid == 0x1234, true);

    // The gap this closes: a payload that answers but could not switch. The opcode check
    // proves the request reached the fake payload, so false is its answer and not a setup failure.
    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, 0, &payload), false);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);

    // A payload older than 2.1.32 sends no result byte.
    TEST_CHECK(test_sa_request(scripting_addition_focus_space, 0x1234, TEST_SA_NO_REPLY, &payload), false);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_FOCUS);
});

TEST_FUNC(sa_other_requests_need_no_result,
{
    struct test_sa_payload payload;

    TEST_CHECK(test_sa_request(scripting_addition_create_space, 0x1234, TEST_SA_NO_REPLY, &payload), true);
    TEST_CHECK(payload.opcode, SA_OPCODE_SPACE_CREATE);
});
