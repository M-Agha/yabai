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

// The one helper that runs. Zero once it was reaped: its pid may belong to another process then.
static pid_t g_test_helper;

static bool test_helper_spawn(char *mode)
{
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(getpid(), path, sizeof(path)) <= 0) return false;

    // In a group of its own the system continues it if the test run dies while it is stopped.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);

    extern char **environ;
    char *arguments[] = { path, mode, NULL };
    if (posix_spawn(&g_test_helper, path, NULL, &attributes, arguments, environ) != 0) g_test_helper = 0;
    posix_spawnattr_destroy(&attributes);
    return g_test_helper != 0;
}

static void test_helper_stop(void)
{
    int status;
    kill(g_test_helper, SIGSTOP);
    waitpid(g_test_helper, &status, WUNTRACED);
}

static void test_helper_kill(void)
{
    if (!g_test_helper) return;

    int status;
    kill(g_test_helper, SIGKILL);
    waitpid(g_test_helper, &status, 0);
    g_test_helper = 0;
}

static void test_retry_init(void)
{
    static bool initialized;
    if (!initialized) {
        g_connection = SLSMainConnectionID();
        ts_init(MEGABYTES(8));
        window_manager_init(&g_window_manager);
        table_init(&g_process_manager.process, 125, hash_psn, compare_psn);

        // No window is tiled, so a space change only looks for windows.
        table_init(&g_space_manager.view, 23, hash_view, compare_view);
        g_space_manager.layout = VIEW_FLOAT;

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

    test_seam_reset();
    memset(&g_window_manager.focused_window_psn, 0, sizeof(ProcessSerialNumber));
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

// Continues the helper, and waits until it answers the AX API without telling yabai.
static bool test_helper_continue(void)
{
    kill(g_test_helper, SIGCONT);
    AXUIElementRef ref = AXUIElementCreateApplication(g_test_helper);
    bool answers = test_run_until(^{
        CFTypeRef role = NULL;
        AXUIElementCopyAttributeValue(ref, kAXRoleAttribute, &role);
        if (role) CFRelease(role);
        return (bool) (role != NULL);
    });
    CFRelease(ref);
    return answers;
}

// A helper that answers the AX API and is known to the process manager, but not observed yet.
static struct process *test_app(void)
{
    test_retry_init();

    if (!AXIsProcessTrusted()) {
        printf("                   the terminal needs Accessibility for this test\n");
        return NULL;
    }

    __block ProcessSerialNumber psn;
    struct process *process = NULL;
    if (test_helper_spawn("--helper") && test_helper_continue() &&
        test_run_until(^{ return (bool) (GetProcessForPID(g_test_helper, &psn) == noErr); })) {
        process = process_create(psn, g_test_helper);
    }

    if (!process) {
        printf("                   the helper app did not start\n");
        test_helper_kill();
        return NULL;
    }

    [(id) process->ns_application release];
    process->ns_application = [[test_regular_application alloc] init];
    table_add(&g_process_manager.process, &process->psn, process);
    return process;
}

// The same, hung by now.
static struct process *test_busy_app(void)
{
    struct process *process = test_app();
    if (process) test_helper_stop();
    return process;
}

// The same, observed. It has no window yet.
static struct application *test_observed_app(void)
{
    struct process *process = test_app();
    if (!process) return NULL;

    EVENT_HANDLER_APPLICATION_LAUNCHED(process, 0);
    test_run_until(^{ return (bool) (window_manager_find_application(&g_window_manager, process->pid) != NULL); });
    return window_manager_find_application(&g_window_manager, process->pid);
}

static void test_app_free(void)
{
    test_helper_kill();

    table_for (struct process *process, g_process_manager.process, {
        struct application *application = window_manager_find_application(&g_window_manager, process->pid);
        if (application) {
            int window_count;
            struct window **window_list = window_manager_find_application_windows(&g_window_manager, application, &window_count);
            for (int j = 0; j < window_count; ++j) {
                window_manager_remove_window(&g_window_manager, window_list[j]->id);
                window_unobserve(window_list[j]);
                window_destroy(window_list[j]);
            }

            window_manager_remove_application(&g_window_manager, application->pid);
            application_unobserve(application);
            application_destroy(application);
        }

        window_manager_remove_lost_front_switched_event(&g_window_manager, process->pid);
        process_destroy(process);
    })

    table_free(&g_process_manager.process);
    table_init(&g_process_manager.process, 125, hash_psn, compare_psn);
    buf_free(g_window_manager.applications_to_refresh);
    g_window_manager.applications_to_refresh = NULL;
    ts_reset();
}

#define TEST_WINDOW_A 0x7fff0001
#define TEST_WINDOW_B 0x7fff0002

static void test_add_window(struct test_window_list *list, uint32_t id) { list->id[list->count++] = id; }
static bool test_has_window(uint32_t id) { return window_manager_find_window(&g_window_manager, id) != NULL; }
static int test_queue_length(void) { return buf_len(g_window_manager.applications_to_refresh); }
static bool test_is_tracked(pid_t pid) { return window_manager_find_application(&g_window_manager, pid) != NULL; }
static bool test_has_lost_front(pid_t pid) { return window_manager_find_lost_front_switched_event(&g_window_manager, pid); }
static bool test_has_focus(struct process *process) { return psn_equals(&g_window_manager.focused_window_psn, &process->psn); }

static void test_begin(void)
{
    window_manager_begin(&g_space_manager, &g_window_manager);
    ts_reset();
}

// Continues the helper and returns whether yabai then tracks it, with every queued event handled.
static bool test_continue_until_tracked(struct process *process)
{
    kill(g_test_helper, SIGCONT);
    bool tracked = test_run_until(^{ return test_is_tracked(process->pid); });
    test_run_once();
    return tracked;
}

TEST_FUNC(busy_app_at_start_is_tracked_once_it_answers,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_begin();
        TEST_CHECK(test_is_tracked(process->pid), false);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);

        // It hangs, so the first call that says so must be the last one of the attempt.
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);

        bool tracked = test_continue_until_tracked(process);
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);

        // Another app is frontmost, and was when yabai started.
        TEST_CHECK(test_has_focus(process), false);
        test_app_free();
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

        bool tracked = test_continue_until_tracked(process);
        TEST_CHECK(tracked, true);
        test_app_free();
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
        test_begin();
        TEST_CHECK(test_has_focus(process), false);

        bool tracked = test_continue_until_tracked(process);
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_focus(process), true);
        test_app_free();
    }
});

TEST_FUNC(busy_front_app_left_by_then_gets_no_focus,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        g_test_seam.fake_front = true;
        g_test_seam.front_psn = process->psn;
        test_begin();
        TEST_CHECK(test_has_lost_front(process->pid), true);
        g_test_seam.front_psn.lowLongOfPSN = 0;

        bool tracked = test_continue_until_tracked(process);
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_focus(process), false);
        TEST_CHECK(test_has_lost_front(process->pid), false);
        test_app_free();
    }
});

// A dead app fails every AX call at once, so it would be tried every 0.1 s for good.
TEST_FUNC(busy_app_that_exits_is_not_tried_again,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        pid_t pid = process->pid;
        __block ProcessSerialNumber psn = process->psn;
        test_begin();
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(test_has_lost_front(pid), true);
        test_helper_kill();

        // The system's own terminated event ends it; the process is freed when it is handled.
        bool forgotten = test_run_until(^{ return (bool) (process_manager_find_process(&g_process_manager, &psn) == NULL); });
        TEST_CHECK(forgotten, true);

        // Only a clock can say that nothing more comes. One second is ten times the delay.
        int launched = 0;
        CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + 1.0;
        while (CFAbsoluteTimeGetCurrent() < end) launched += test_run_once();
        TEST_CHECK(launched, 0);

        // Another app may get its pid.
        TEST_CHECK(test_has_lost_front(pid), false);
        test_app_free();
    }
});

// Each attempt is caused by the one before it: nothing but the run loop turns here.
TEST_FUNC(retry_delay_grows_with_each_timeout,
{
    struct process *process = test_busy_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        test_begin();
        bool retried = test_run_until(^{ return (bool) (g_test_seam.retry_count >= 4); });
        TEST_CHECK(retried, true);
        TEST_CHECK(g_test_seam.notification_timeouts, 4);
        TEST_CHECK(g_test_seam.retry_delay_ms[0], 200);
        TEST_CHECK(g_test_seam.retry_delay_ms[1], 400);
        TEST_CHECK(g_test_seam.retry_delay_ms[2], 800);
        TEST_CHECK(g_test_seam.retry_delay_ms[3], 1600);

        // A fast failure in between is retried soon, and the next timeout goes on from where it was.
        int delay = 1000 * window_manager_observe_retry_delay(process, false);
        TEST_CHECK(delay, 100);
        delay = 1000 * window_manager_observe_retry_delay(process, true);
        TEST_CHECK(delay, 3200);
        delay = 1000 * window_manager_observe_retry_delay(process, true);
        TEST_CHECK(delay, 6400);

        // An app that hangs for hours: a shift by the number of timeouts wraps around after 31.
        for (int i = 0; i < 100; ++i) {
            delay = 1000 * window_manager_observe_retry_delay(process, true);
            if (delay != 10000) break;
        }
        TEST_CHECK(delay, 10000);
        test_app_free();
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
    bool spawned = test_helper_spawn("--helper-without-ax");
    TEST_CHECK(spawned, true);

    if (spawned) {
        process.pid = g_test_helper;
        for (int i = 0; i < 3; ++i) {
            struct application *application = window_manager_observe_application(&process);
            TEST_CHECK(application == NULL, true);
            TEST_CHECK(g_test_seam.retry_delay_ms[i], 100);
        }
        TEST_CHECK(g_test_seam.retry_count, 3);
        TEST_CHECK(g_test_seam.notification_timeouts, 3);
        TEST_CHECK(process.ax_timeout_count, 0);
        test_helper_kill();
    }
});

TEST_FUNC(app_that_can_not_be_observed_is_not_retried,
{
    struct process *process = test_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        g_test_seam.notification_error = kAXErrorNotificationUnsupported;
        test_begin();
        TEST_CHECK(test_is_tracked(process->pid), false);
        TEST_CHECK(g_test_seam.notification_calls, 7);
        TEST_CHECK(g_test_seam.retry_count, 0);
        test_app_free();
    }
});

TEST_FUNC(app_that_hangs_half_way_is_retried,
{
    struct process *process = test_app();
    TEST_CHECK(process != NULL, true);
    if (process) {
        g_test_seam.stop_pid = g_test_helper;
        g_test_seam.stop_at_call = 4;
        test_begin();
        TEST_CHECK(test_is_tracked(process->pid), false);
        TEST_CHECK(g_test_seam.notification_calls, 4);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.retry_count, 1);

        // Nothing it registered may stay: the application it reports to is gone.
        TEST_CHECK(g_test_seam.notification_removals, 3);

        bool tracked = test_continue_until_tracked(process);
        TEST_CHECK(tracked, true);
        test_app_free();
    }
});

static bool test_look_for_windows(struct application *application, int refresh_index)
{
    bool resolved = window_manager_add_existing_application_windows(&g_space_manager, &g_window_manager, application, refresh_index);
    ts_reset();
    return resolved;
}

// The app hangs at the given registration of a window while yabai looks for its windows.
static bool test_hang_while_looking(struct application *application, int refresh_index, int call)
{
    g_test_seam.notification_calls = 0;
    g_test_seam.notification_timeouts = 0;
    g_test_seam.stop_at_call = call;
    g_test_seam.stop_pid = g_test_helper;
    return test_look_for_windows(application, refresh_index);
}

TEST_FUNC(window_scan_stops_when_the_app_stops_answering,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.attribute_timeouts = 0;
        g_test_seam.continue_pid = g_test_helper;
        test_helper_stop();
        test_look_for_windows(application, -1);

        // One for the list of windows, one for the first element.
        TEST_CHECK(g_test_seam.attribute_timeouts, 2);

        // Looked for again when the app is activated or the space changes.
        TEST_CHECK(test_queue_length(), 1);
        test_app_free();
    }
});

TEST_FUNC(window_scan_goes_past_invalid_elements,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.scan_window_id = TEST_WINDOW_A;
        g_test_seam.scan_element_id = 100;
        g_test_seam.invalid_elements = 0;
        test_look_for_windows(application, -1);
        TEST_CHECK(g_test_seam.invalid_elements > 0, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
        test_app_free();
    }
});

TEST_FUNC(window_of_an_app_that_hangs_is_looked_for_later,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(application, -1, 1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);
        TEST_CHECK(test_queue_length(), 1);

        // A second entry would outlive the app: only one is removed when it terminates.
        bool answers = test_helper_continue();
        TEST_CHECK(answers, true);
        test_hang_while_looking(application, -1, 1);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(test_queue_length(), 1);
        test_app_free();
    }
});

// One window is lost, and then the scan for the other one stops.
TEST_FUNC(window_scan_that_stops_after_a_lost_window_queues_once,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_B);
        g_test_seam.attribute_timeouts = 0;
        g_test_seam.continue_pid = g_test_helper;
        test_hang_while_looking(application, -1, 1);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.attribute_timeouts, 1);
        TEST_CHECK(test_queue_length(), 1);
        test_app_free();
    }
});

TEST_FUNC(window_that_can_not_be_observed_is_not_looked_for,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.notification_error = kAXErrorNotificationUnsupported;
        test_look_for_windows(application, -1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(test_queue_length(), 0);
        test_app_free();
    }
});

TEST_FUNC(window_still_lost_keeps_being_looked_for,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(application, -1, 1);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        bool resolved = test_hang_while_looking(application, 0, 1);
        TEST_CHECK(resolved, false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        resolved = test_look_for_windows(application, 0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
        test_app_free();
    }
});

// The app reports a window that yabai leaves out of the window server's list, as it does for a
// child window. Every window in that list is tracked, and still one is lost.
TEST_FUNC(window_only_the_app_reports_keeps_being_looked_for,
{
    struct application *application = test_observed_app();
    TEST_CHECK(application != NULL, true);
    if (application) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_B);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(application, -1, array_count(ax_window_notification) + 1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        bool resolved = test_hang_while_looking(application, 0, 1);
        TEST_CHECK(resolved, false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        resolved = test_look_for_windows(application, 0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), true);
        TEST_CHECK(test_queue_length(), 0);
        test_app_free();
    }
});

static bool test_lose_window(struct application *application)
{
    test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
    test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
    test_hang_while_looking(application, -1, 1);
    return !test_has_window(TEST_WINDOW_A) && test_helper_continue();
}

TEST_FUNC(lost_window_is_found_when_the_app_is_activated,
{
    struct application *application = test_observed_app();
    bool lost = application && test_lose_window(application);
    TEST_CHECK(lost, true);
    if (lost) {
        EVENT_HANDLER_APPLICATION_FRONT_SWITCHED(process_manager_find_process(&g_process_manager, &application->psn), 0);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
    }
    if (application) test_app_free();
});

TEST_FUNC(lost_window_is_found_when_the_space_changes,
{
    struct application *application = test_observed_app();
    bool lost = application && test_lose_window(application);
    TEST_CHECK(lost, true);
    if (lost) {
        EVENT_HANDLER_SPACE_CHANGED(NULL, 0);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
    }
    if (application) test_app_free();
});
