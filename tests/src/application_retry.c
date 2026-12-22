// An app that cannot answer the AX API when yabai asks must be asked again, at yabai's start
// as after a launch, or its windows stay out of reach until it is relaunched.
//
// The app is this binary run again with --helper: an accessory app without a window or a Dock
// icon, which the running yabai does not observe. Stopped with SIGSTOP, every AX call to it
// fails with kAXErrorCannotComplete after the messaging timeout. A stand-in for its
// NSRunningApplication says it is a regular app, as yabai only observes those.
//
// These need Accessibility for the terminal, and fail without it.
#define TEST_WAIT_SECONDS 60

@interface test_regular_application : NSObject
@end

@implementation test_regular_application
- (NSApplicationActivationPolicy)activationPolicy { return NSApplicationActivationPolicyRegular; }
- (BOOL)isFinishedLaunching { return YES; }
@end

static int test_helper_main(char *mode)
{
    // Never outlive a test run that was killed.
    alarm(300);

    // An app that has no AX server: every AX call fails at once.
    if (string_equals(mode, "--helper-without-ax")) for (;;) pause();

    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp run];
    return 0;
}

static pid_t test_helper_spawn(char *mode)
{
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(getpid(), path, sizeof(path)) <= 0) return 0;

    // In a group of its own the system continues it if the test run dies while it is stopped.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);

    extern char **environ;
    char *arguments[] = { path, mode, NULL };
    pid_t pid = 0;
    if (posix_spawn(&pid, path, NULL, &attributes, arguments, environ) != 0) pid = 0;
    posix_spawnattr_destroy(&attributes);
    return pid;
}

static void test_retry_init(void)
{
    static bool initialized;
    if (!initialized) {
        g_connection = SLSMainConnectionID();
        ts_init(MEGABYTES(8));
        window_manager_init(&g_window_manager);
        table_init(&g_process_manager.process, 125, hash_psn, compare_psn);

        // The queue without its thread: the tests handle the events themselves.
        memory_pool_init(&g_event_loop.pool, KILOBYTES(512));
        g_event_loop.semaphore = sem_open("yabai_test_event_loop_semaphore", O_CREAT, 0600, 0);
        sem_unlink("yabai_test_event_loop_semaphore");
        g_event_loop.head = memory_pool_push(&g_event_loop.pool, sizeof(struct event));
        g_event_loop.head->next = NULL;
        g_event_loop.tail = g_event_loop.head;

        EventTypeSpec terminated = { kEventClassApplication, kEventAppTerminated };
        InstallEventHandler(GetApplicationEventTarget(), NewEventHandlerUPP(process_handler), 1, &terminated, &g_process_manager, NULL);
        initialized = true;
    }

    memset(&g_test_seam, 0, sizeof(g_test_seam));
    memset(&g_window_manager.focused_window_psn, 0, sizeof(ProcessSerialNumber));
    g_process_manager.front_pid = 0;
}

// Runs the main run loop once and handles what it queued. Returns the number of launched events.
static int test_run_once(void)
{
    int launched = 0;

    EventRef event;
    while (ReceiveNextEvent(0, NULL, 0.01, true, &event) == noErr) {
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }

    for (struct event *next = g_event_loop.head->next; next; next = next->next) {
        g_event_loop.head = next;
        switch (next->type) {
        default: break;
        case APPLICATION_LAUNCHED:       ++launched; EVENT_HANDLER_APPLICATION_LAUNCHED(next->context, 0); break;
        case APPLICATION_TERMINATED:     EVENT_HANDLER_APPLICATION_TERMINATED(next->context, 0);           break;
        case APPLICATION_FRONT_SWITCHED: EVENT_HANDLER_APPLICATION_FRONT_SWITCHED(next->context, 0);       break;
        }
        ts_reset();
    }

    return launched;
}

static bool test_run_until(bool (^done)(void))
{
    CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + TEST_WAIT_SECONDS;
    while (!done()) {
        if (CFAbsoluteTimeGetCurrent() > deadline) return false;
        test_run_once();
    }
    return true;
}

static void test_helper_stop(pid_t pid)
{
    int status;
    kill(pid, SIGSTOP);
    waitpid(pid, &status, WUNTRACED);
}

static void test_helper_kill(pid_t pid)
{
    int status;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
}

// A helper that answered the AX API, is known to the process manager, and is stopped by now.
static struct process *test_busy_app(void)
{
    test_retry_init();

    if (!AXIsProcessTrusted()) {
        printf("                   the terminal needs Accessibility for this test\n");
        return NULL;
    }

    pid_t pid = test_helper_spawn("--helper");
    if (!pid) return NULL;

    __block ProcessSerialNumber psn;
    AXUIElementRef ref = AXUIElementCreateApplication(pid);
    bool answers = test_run_until(^{
        CFTypeRef role = NULL;
        AXUIElementCopyAttributeValue(ref, kAXRoleAttribute, &role);
        if (!role) return (bool) false;
        CFRelease(role);
        return (bool) (GetProcessForPID(pid, &psn) == noErr);
    });
    CFRelease(ref);

    struct process *process = answers ? process_create(psn, pid) : NULL;
    if (!process) {
        printf("                   the helper app did not start\n");
        test_helper_kill(pid);
        return NULL;
    }

    [(id) process->ns_application release];
    process->ns_application = [[test_regular_application alloc] init];
    table_add(&g_process_manager.process, &process->psn, process);
    test_helper_stop(pid);
    return process;
}

static void test_busy_app_free(struct process *process)
{
    struct application *application = window_manager_find_application(&g_window_manager, process->pid);
    test_helper_kill(process->pid);

    if (application) {
        window_manager_remove_application(&g_window_manager, process->pid);
        application_unobserve(application);
        application_destroy(application);
    }

    window_manager_remove_lost_front_switched_event(&g_window_manager, process->pid);
    table_remove(&g_process_manager.process, &process->psn);
    process_destroy(process);
}

static bool test_is_tracked(pid_t pid)
{
    return window_manager_find_application(&g_window_manager, pid) != NULL;
}

// Continues the helper and returns whether yabai then tracks it, with every queued event handled.
static bool test_continue_until_tracked(struct process *process)
{
    pid_t pid = process->pid;
    kill(pid, SIGCONT);
    bool tracked = test_run_until(^{ return test_is_tracked(pid); });
    test_run_once();
    return tracked;
}

TEST_FUNC(busy_app_at_start_is_tracked_once_it_answers,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        window_manager_begin(&g_space_manager, &g_window_manager);
        TEST_CHECK(test_is_tracked(process->pid), false);

        // It hangs, so the first call that says so must be the last one of the attempt.
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);

        TEST_CHECK(test_continue_until_tracked(process), true);
        test_busy_app_free(process);
    }
});

TEST_FUNC(busy_launched_app_is_tracked_once_it_answers,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        EVENT_HANDLER_APPLICATION_LAUNCHED(process, 0);
        TEST_CHECK(test_is_tracked(process->pid), false);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);

        TEST_CHECK(test_continue_until_tracked(process), true);
        test_busy_app_free(process);
    }
});

// The app that is frontmost at yabai's start never causes a front switched event.
TEST_FUNC(busy_front_app_at_start_gets_the_focus,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        g_test_seam.fake_front = true;
        g_test_seam.front_psn = process->psn;
        g_process_manager.front_pid = process->pid;

        window_manager_begin(&g_space_manager, &g_window_manager);
        TEST_CHECK(psn_equals(&g_window_manager.focused_window_psn, &process->psn), false);

        TEST_CHECK(test_continue_until_tracked(process), true);
        TEST_CHECK(psn_equals(&g_window_manager.focused_window_psn, &process->psn), true);
        test_busy_app_free(process);
    }
});

TEST_FUNC(busy_front_app_left_by_then_gets_no_focus,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        g_test_seam.fake_front = true;
        g_test_seam.front_psn = process->psn;
        g_process_manager.front_pid = process->pid;

        window_manager_begin(&g_space_manager, &g_window_manager);
        TEST_CHECK(window_manager_find_lost_front_switched_event(&g_window_manager, process->pid), true);
        g_test_seam.front_psn.lowLongOfPSN = 0;

        TEST_CHECK(test_continue_until_tracked(process), true);
        TEST_CHECK(psn_equals(&g_window_manager.focused_window_psn, &process->psn), false);
        TEST_CHECK(window_manager_find_lost_front_switched_event(&g_window_manager, process->pid), false);
        test_busy_app_free(process);
    }
});

// A dead app fails every AX call at once, so it would be tried every 0.1 s for good.
TEST_FUNC(busy_app_that_exits_is_not_tried_again,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        __block ProcessSerialNumber psn = process->psn;
        window_manager_begin(&g_space_manager, &g_window_manager);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        test_helper_kill(process->pid);

        // The system's own terminated event ends it; the process is freed when it is handled.
        bool forgotten = test_run_until(^{ return (bool) (process_manager_find_process(&g_process_manager, &psn) == NULL); });
        TEST_CHECK(forgotten, true);

        // Only a clock can say that nothing more comes. One second is ten times the delay.
        int launched = 0;
        CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + 1.0;
        while (CFAbsoluteTimeGetCurrent() < end) launched += test_run_once();
        TEST_CHECK(launched, 0);
        if (!forgotten) test_busy_app_free(process);
    }
});

static int test_attempt_delay_ms(struct process *process)
{
    g_test_seam.dispatch_delay = 0;
    if (window_manager_observe_application(process)) return -1;
    return (int) (g_test_seam.dispatch_delay / NSEC_PER_MSEC);
}

TEST_FUNC(retry_delay_grows_with_each_timeout,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        TEST_CHECK(test_attempt_delay_ms(process), 200);
        TEST_CHECK(test_attempt_delay_ms(process), 400);

        // A fast failure in between is retried soon, and the next timeout goes on from where it was.
        TEST_CHECK((int) (1000 * window_manager_observe_retry_delay(process, false)), 100);
        TEST_CHECK((int) (1000 * window_manager_observe_retry_delay(process, true)), 800);

        for (int i = 0; i < 40; ++i) window_manager_observe_retry_delay(process, true);
        TEST_CHECK((int) (1000 * window_manager_observe_retry_delay(process, true)), 10000);
        test_busy_app_free(process);
    }
});

// An app that is still launching has no AX server yet. It must be picked up as soon as it has one.
TEST_FUNC(retry_delay_stays_short_after_a_fast_failure,
{
    test_retry_init();
    struct process process;
    memset(&process, 0, sizeof(struct process));
    process.name = "test";
    process.psn.lowLongOfPSN = 0x7ffffff0;
    process.pid = test_helper_spawn("--helper-without-ax");
    TEST_CHECK(process.pid != 0, true);

    if (process.pid) {
        for (int i = 0; i < 3; ++i) TEST_CHECK(test_attempt_delay_ms(&process), 100);
        TEST_CHECK(g_test_seam.notification_timeouts, 3);
        TEST_CHECK(process.ax_timeout_count, 0);
        test_helper_kill(process.pid);
    }
});

static struct application *test_answering_app(struct process *process)
{
    kill(process->pid, SIGCONT);
    EVENT_HANDLER_APPLICATION_LAUNCHED(process, 0);
    test_continue_until_tracked(process);
    return window_manager_find_application(&g_window_manager, process->pid);
}

// Looks for windows of the helper as if every window on screen were one of them. It has none, so
// the scan of its AX elements runs to the end unless something stops it.
static void test_scan_for_windows(struct application *application)
{
    application->connection = 0;
    window_manager_add_existing_application_windows(&g_space_manager, &g_window_manager, application, -1);
    ts_reset();
}

static void test_answering_app_free(struct process *process)
{
    buf_free(g_window_manager.applications_to_refresh);
    g_window_manager.applications_to_refresh = NULL;
    test_busy_app_free(process);
}

TEST_FUNC(window_scan_stops_when_the_app_stops_answering,
{
    struct process *process = test_busy_app();
    struct application *application = process ? test_answering_app(process) : NULL;
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_helper_stop(process->pid);
        g_test_seam.attribute_timeouts = 0;
        g_test_seam.continue_pid = process->pid;
        test_scan_for_windows(application);

        // One for the list of windows, one for the first element.
        TEST_CHECK(g_test_seam.attribute_timeouts, 2);

        // Looked for again when the app is activated or the space changes.
        TEST_CHECK(buf_len(g_window_manager.applications_to_refresh), 1);
    }
    if (process) test_answering_app_free(process);
});

TEST_FUNC(window_scan_goes_past_unknown_elements,
{
    struct process *process = test_busy_app();
    struct application *application = process ? test_answering_app(process) : NULL;
    TEST_CHECK(application != NULL, true);
    if (application) {
        g_test_seam.attribute_calls = 0;
        test_scan_for_windows(application);
        TEST_CHECK(g_test_seam.attribute_calls >= 0x7fff, true);
    }
    if (process) test_answering_app_free(process);
});

// The app answers until yabai observes the window. The window is made up from the app's own element.
static struct window *test_add_window_while_app_hangs(struct application *application)
{
    g_test_seam.stop_pid = application->pid;
    CFRetain(application->ref);
    struct window *window = window_manager_create_and_add_window(&g_space_manager, &g_window_manager, application, application->ref, TEST_FAKE_WINDOW_ID, false);
    ts_reset();
    return window;
}

TEST_FUNC(window_of_an_app_that_hangs_is_looked_for_later,
{
    struct process *process = test_busy_app();
    struct application *application = process ? test_answering_app(process) : NULL;
    TEST_CHECK(application != NULL, true);
    if (application) {
        TEST_CHECK(buf_len(g_window_manager.applications_to_refresh), 0);
        TEST_CHECK(test_add_window_while_app_hangs(application) == NULL, true);
        TEST_CHECK(buf_len(g_window_manager.applications_to_refresh), 1);

        // A second entry would outlive the app: only one is removed when it terminates.
        kill(process->pid, SIGCONT);
        TEST_CHECK(test_add_window_while_app_hangs(application) == NULL, true);
        TEST_CHECK(buf_len(g_window_manager.applications_to_refresh), 1);
    }
    if (process) test_answering_app_free(process);
});

// All windows but the last are tracked already, and yabai counts as many as the app reports.
static void test_refresh_lost_window(struct process *process, struct application *application, bool *kept, bool *resolved)
{
    int count = 0;
    application->connection = 0;
    window_manager_existing_application_window_list(application, &count);
    ts_reset();
    if (!count) return;

    struct window tracked;
    memset(&tracked, 0, sizeof(struct window));
    for (int i = 0; i < count - 1; ++i) {
        uint32_t window_id = TEST_FAKE_WINDOW_ID + i;
        table_add(&g_window_manager.window, &window_id, &tracked);
    }

    uint32_t lost_id = TEST_FAKE_WINDOW_ID + count - 1;
    buf_push(g_window_manager.applications_to_refresh, application);
    g_test_seam.fake_window_count = count;
    g_test_seam.stop_pid = process->pid;
    bool result = window_manager_add_existing_application_windows(&g_space_manager, &g_window_manager, application, 0);
    ts_reset();
    *kept = !result && !window_manager_find_window(&g_window_manager, lost_id) && buf_len(g_window_manager.applications_to_refresh) == 1;

    kill(process->pid, SIGCONT);
    *resolved = test_run_until(^{
        bool done = window_manager_add_existing_application_windows(&g_space_manager, &g_window_manager, application, 0);
        ts_reset();
        return done;
    }) && buf_len(g_window_manager.applications_to_refresh) == 0;
    g_test_seam.fake_window_count = 0;

    struct window *window = window_manager_find_window(&g_window_manager, lost_id);
    *resolved = *resolved && window;
    if (window) {
        window_unobserve(window);
        window_destroy(window);
    }

    for (int i = 0; i < count; ++i) window_manager_remove_window(&g_window_manager, TEST_FAKE_WINDOW_ID + i);
}

TEST_FUNC(window_still_lost_keeps_being_looked_for,
{
    struct process *process = test_busy_app();
    struct application *application = process ? test_answering_app(process) : NULL;
    TEST_CHECK(application != NULL, true);
    if (application) {
        bool kept = false;
        bool resolved = false;
        test_refresh_lost_window(process, application, &kept, &resolved);
        TEST_CHECK(kept, true);
        TEST_CHECK(resolved, true);
    }
    if (process) test_answering_app_free(process);
});
