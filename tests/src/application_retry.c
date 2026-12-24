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

// The app that a test is about. The process and the application that yabai keeps for it are freed
// when it exits, which the system can report whenever events are handled: look them up again.
static struct
{
    pid_t pid;
    ProcessSerialNumber psn;
} g_test_app;

static struct process *test_process(void) { return process_manager_find_process(&g_process_manager, &g_test_app.psn); }
static struct application *test_application(void) { return window_manager_find_application(&g_window_manager, g_test_app.pid); }

static void test_retry_init(void)
{
    static bool initialized;
    if (!initialized) {
        g_connection = SLSMainConnectionID();
        if (!g_temp_storage.size) ts_init(MEGABYTES(8));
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
    memset(&g_test_app, 0, sizeof(g_test_app));
    memset(&g_window_manager.focused_window_psn, 0, sizeof(ProcessSerialNumber));
    g_process_manager.front_pid = 0;
}

// Handles what is queued, as the event loop would. Returns the number of launched events.
static int test_handle_events(void)
{
    int launched = 0;
    for (struct event *next = g_event_loop.head->next; next; next = next->next) {
        g_event_loop.head = next;
        switch (next->type) {
        default: break;
        case APPLICATION_LAUNCHED:       ++launched; EVENT_HANDLER_APPLICATION_LAUNCHED(next->context, 0); break;
        case APPLICATION_FRONT_SWITCHED: EVENT_HANDLER_APPLICATION_FRONT_SWITCHED(next->context, 0);       break;
        case WINDOW_SCAN:                EVENT_HANDLER_WINDOW_SCAN(next->context, 0);                      break;
        case APPLICATION_TERMINATED:
            for (struct event *later = next->next; later; later = later->next) {
                if (later->context != next->context) continue;
                later->type = WINDOW_CREATED; // not handled here
                ++g_test_seam.events_of_freed_process;
            }
            EVENT_HANDLER_APPLICATION_TERMINATED(next->context, 0);
            break;
        }
        ts_reset();
    }

    return launched;
}

// Runs the main run loop once and handles what it queued. Returns the number of launched events.
static int test_run_once(void)
{
    EventRef event;
    while (ReceiveNextEvent(0, NULL, 0.01, true, &event) == noErr) {
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }

    return test_handle_events();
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

// Returns how many events were queued for a process that was freed before their turn. In yabai each
// of them is a use of freed memory.
static int test_app_free(void)
{
    // Nothing may stay queued that reaches what is freed here.
    test_handle_events();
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
    buf_free(g_window_manager.applications_to_scan);
    g_window_manager.applications_to_scan = NULL;
    ts_reset();
    return g_test_seam.events_of_freed_process;
}

// Ends a test, which fails if yabai queued such an event.
#define TEST_APP_FREE() { int events_of_freed_process = test_app_free(); TEST_CHECK(events_of_freed_process, 0); }

// A helper that answers the AX API and is known to the process manager, but not observed yet.
static bool test_app(void)
{
    test_retry_init();

    if (!AXIsProcessTrusted()) {
        printf("                   the terminal needs Accessibility for this test\n");
        return false;
    }

    __block ProcessSerialNumber psn;
    struct process *process = NULL;
    if (test_helper_spawn("--helper") && test_helper_continue() &&
        test_run_until(^{ return (bool) (GetProcessForPID(g_test_helper, &psn) == noErr); })) {
        process = process_create(psn, g_test_helper);
    }

    if (!process) {
        printf("                   the helper app did not start\n");
        test_app_free();
        return false;
    }

    g_test_app.pid = process->pid;
    g_test_app.psn = process->psn;
    [(id) process->ns_application release];
    process->ns_application = [[test_regular_application alloc] init];
    table_add(&g_process_manager.process, &process->psn, process);
    return true;
}

// The same, hung by now.
static bool test_busy_app(void)
{
    if (!test_app()) return false;
    test_helper_stop();
    return true;
}

// The events of the app, handled as the event loop would.
static void test_launched(void)
{
    struct process *process = test_process();
    if (process) EVENT_HANDLER_APPLICATION_LAUNCHED(process, 0);
    ts_reset();
}

static void test_front_switched(void)
{
    struct process *process = test_process();
    if (process) EVENT_HANDLER_APPLICATION_FRONT_SWITCHED(process, 0);
    ts_reset();
}

// The app, observed. It has no window yet.
static bool test_observed_app(void)
{
    if (!test_app()) return false;

    test_launched();
    if (test_run_until(^{ return (bool) (test_application() != NULL); })) return true;

    printf("                   the helper app was not observed\n");
    test_app_free();
    return false;
}

// Another app, tracked already. It does not exist, so every AX call to it fails at once.
static ProcessSerialNumber test_other_app(void)
{
    struct process *process = malloc(sizeof(struct process));
    memset(process, 0, sizeof(struct process));
    process->name = strdup("other");
    process->pid = 0x7ffffff0;
    process->psn.lowLongOfPSN = 0x7ffffff0;
    table_add(&g_process_manager.process, &process->psn, process);
    window_manager_add_application(&g_window_manager, application_create(process));
    return process->psn;
}

// What the system tells yabai's main thread, which queues it for the event loop.
static void test_system_reports(UInt32 kind, ProcessSerialNumber psn)
{
    EventRef event;
    CreateEvent(NULL, kEventClassApplication, kind, 0, kEventAttributeNone, &event);
    SetEventParameter(event, kEventParamProcessID, typeProcessSerialNumber, sizeof(psn), &psn);
    process_handler(NULL, event, &g_process_manager);
    ReleaseEvent(event);
}

#define TEST_WINDOW_A 0x7fff0001
#define TEST_WINDOW_B 0x7fff0002

static void test_add_window(struct test_window_list *list, uint32_t id) { list->id[list->count++] = id; }
static bool test_has_window(uint32_t id) { return window_manager_find_window(&g_window_manager, id) != NULL; }
static int test_queue_length(void) { return buf_len(g_window_manager.applications_to_refresh); }
static bool test_is_tracked(void) { return test_application() != NULL; }
static bool test_has_lost_front(void) { return window_manager_find_lost_front_switched_event(&g_window_manager, g_test_app.pid); }
static bool test_has_focus(ProcessSerialNumber psn) { return psn_equals(&g_window_manager.focused_window_psn, &psn); }

static void test_begin(void)
{
    window_manager_begin(&g_space_manager, &g_window_manager);
    ts_reset();
}

// The app is frontmost, and was when yabai started.
static void test_make_front(void)
{
    g_test_seam.fake_front = true;
    g_test_seam.front_psn = g_test_app.psn;
    g_process_manager.front_pid = g_test_app.pid;
}

// Continues the helper and returns whether yabai then tracks it, with every queued event handled.
static bool test_continue_until_tracked(void)
{
    kill(g_test_helper, SIGCONT);
    bool tracked = test_run_until(^{ return test_is_tracked(); });
    test_run_once();
    return tracked;
}

// The hung app answers again once this many reads of an attribute timed out.
static void test_continue_at_timeout(int timeout)
{
    g_test_seam.attribute_timeouts = 0;
    g_test_seam.continue_at_timeout = timeout;
    g_test_seam.continue_pid = g_test_helper;
}

TEST_FUNC(app_that_answers_at_start_has_its_windows,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_begin();
        TEST_CHECK(test_is_tracked(), true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(g_test_seam.retry_count, 0);
        TEST_CHECK(test_has_lost_front(), false);
        TEST_APP_FREE();
    }
});

TEST_FUNC(busy_app_at_start_is_tracked_once_it_answers,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_begin();
        TEST_CHECK(test_is_tracked(), false);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);

        // It is in the background. The system reports it when that changes, so nothing was lost.
        TEST_CHECK(test_has_lost_front(), false);

        // It hangs, so the first call that says so must be the last one of the attempt.
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);

        bool tracked = test_continue_until_tracked();
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_has_focus(g_test_app.psn), false);
        TEST_APP_FREE();
    }
});

TEST_FUNC(busy_launched_app_is_tracked_once_it_answers,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_launched();
        TEST_CHECK(test_is_tracked(), false);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);

        bool tracked = test_continue_until_tracked();
        TEST_CHECK(tracked, true);
        TEST_APP_FREE();
    }
});

// The app that is frontmost at yabai's start never causes a front switched event.
TEST_FUNC(busy_front_app_at_start_gets_the_focus,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_make_front();
        test_begin();
        TEST_CHECK(test_has_focus(g_test_app.psn), false);

        bool tracked = test_continue_until_tracked();
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_focus(g_test_app.psn), true);
        TEST_CHECK(test_has_lost_front(), false);
        TEST_APP_FREE();
    }
});

TEST_FUNC(busy_front_app_left_by_then_gets_no_focus,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_make_front();
        test_begin();
        TEST_CHECK(test_has_lost_front(), true);
        g_test_seam.front_psn.lowLongOfPSN = 0;

        bool tracked = test_continue_until_tracked();
        TEST_CHECK(tracked, true);
        TEST_CHECK(test_has_focus(g_test_app.psn), false);
        TEST_CHECK(test_has_lost_front(), false);
        TEST_APP_FREE();
    }
});

// The system reports the front switch of an app that is launched, so no event was lost.
TEST_FUNC(front_app_with_no_lost_event_gets_no_replay,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_make_front();
        test_launched();
        test_run_once();
        TEST_CHECK(test_is_tracked(), true);
        TEST_CHECK(test_has_focus(g_test_app.psn), false);
        TEST_APP_FREE();
    }
});

// The main thread can queue an event while the event loop handles the launch. These two come right
// after yabai saw that the app is frontmost, which is as late as they can still be a surprise.
TEST_FUNC(front_app_that_exits_during_its_launch_is_not_used_again,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_make_front();
        test_front_switched();
        TEST_CHECK(test_has_lost_front(), true);

        g_test_seam.after_front_query = ^{ test_system_reports(kEventAppTerminated, g_test_app.psn); };
        test_launched();
        TEST_CHECK(test_has_focus(g_test_app.psn), true);

        test_run_once();
        TEST_CHECK(test_is_tracked(), false);
        TEST_APP_FREE();
    }
});

TEST_FUNC(newer_front_switch_during_a_launch_wins,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        ProcessSerialNumber other = test_other_app();
        test_make_front();
        test_front_switched();
        TEST_CHECK(test_has_lost_front(), true);

        g_test_seam.after_front_query = ^{ test_system_reports(kEventAppFrontSwitched, other); };
        test_launched();
        TEST_CHECK(test_has_focus(g_test_app.psn), true);

        test_run_once();
        TEST_CHECK(test_has_focus(other), true);
        TEST_APP_FREE();
    }
});

// A dead app fails every AX call at once, so it would be tried every 0.1 s for good.
TEST_FUNC(busy_app_that_exits_is_not_tried_again,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_make_front();
        test_begin();
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(test_has_lost_front(), true);
        test_helper_kill();

        // The system's own terminated event ends it; the process is freed when it is handled.
        bool forgotten = test_run_until(^{ return (bool) (test_process() == NULL); });
        TEST_CHECK(forgotten, true);

        // Only a clock can say that nothing more comes. One second is ten times the delay.
        int launched = 0;
        CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + 1.0;
        while (CFAbsoluteTimeGetCurrent() < end) launched += test_run_once();
        TEST_CHECK(launched, 0);

        // Another app may get its pid.
        TEST_CHECK(test_has_lost_front(), false);
        TEST_APP_FREE();
    }
});

// Each attempt is caused by the one before it: nothing but the run loop turns here.
TEST_FUNC(retry_delay_grows_with_each_timeout,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_begin();
        bool retried = test_run_until(^{ return (bool) (g_test_seam.retry_count >= 4); });
        TEST_CHECK(retried, true);
        TEST_CHECK(g_test_seam.notification_timeouts, 4);
        TEST_CHECK(g_test_seam.retry_delay_ms[0], 200);
        TEST_CHECK(g_test_seam.retry_delay_ms[1], 400);
        TEST_CHECK(g_test_seam.retry_delay_ms[2], 800);
        TEST_CHECK(g_test_seam.retry_delay_ms[3], 1600);

        struct process *process = test_process();
        TEST_CHECK(process != NULL, true);
        if (process) {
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
        }
        TEST_APP_FREE();
    }
});

// The app has hung for minutes, so the count is at its bound. The test plays the retries itself
// instead of waiting for them.
TEST_FUNC(retry_goes_on_at_the_longest_delay,
{
    bool ready = test_busy_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_process()->ax_timeout_count = 7;
        test_begin();
        TEST_CHECK(g_test_seam.retry_count, 1);
        TEST_CHECK(g_test_seam.retry_delay_ms[0], 10000);

        test_launched();
        TEST_CHECK(g_test_seam.notification_timeouts, 2);
        TEST_CHECK(g_test_seam.retry_count, 2);
        TEST_CHECK(g_test_seam.retry_delay_ms[1], 10000);
        TEST_CHECK(test_is_tracked(), false);

        bool answers = test_helper_continue();
        TEST_CHECK(answers, true);
        test_launched();
        TEST_CHECK(test_is_tracked(), true);
        TEST_APP_FREE();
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
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        g_test_seam.notification_error = kAXErrorNotificationUnsupported;
        test_begin();
        TEST_CHECK(test_is_tracked(), false);
        TEST_CHECK(g_test_seam.notification_calls, 7);
        TEST_CHECK(g_test_seam.retry_count, 0);
        TEST_APP_FREE();
    }
});

TEST_FUNC(app_that_hangs_half_way_is_retried,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        g_test_seam.stop_pid = g_test_helper;
        g_test_seam.stop_at_call = 4;
        test_begin();
        TEST_CHECK(test_is_tracked(), false);
        TEST_CHECK(g_test_seam.notification_calls, 4);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.retry_count, 1);

        // Nothing it registered may stay: the application it reports to is gone.
        TEST_CHECK(g_test_seam.notification_removals, 3);

        bool tracked = test_continue_until_tracked();
        TEST_CHECK(tracked, true);
        TEST_APP_FREE();
    }
});

static bool test_look_for_windows(int refresh_index)
{
    struct application *application = test_application();
    bool resolved = application && window_manager_add_existing_application_windows(&g_space_manager, &g_window_manager, application, refresh_index);
    ts_reset();
    return resolved;
}

// The app hangs at the given registration of a window while yabai looks for its windows.
static bool test_hang_while_looking(int refresh_index, int call)
{
    g_test_seam.notification_calls = 0;
    g_test_seam.notification_timeouts = 0;
    g_test_seam.notification_removals = 0;
    g_test_seam.stop_at_call = call;
    g_test_seam.stop_pid = g_test_helper;
    return test_look_for_windows(refresh_index);
}

TEST_FUNC(window_scan_stops_when_the_app_stops_answering,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);

        // A scan that does not stop would take hours.
        test_continue_at_timeout(5);
        test_helper_stop();
        test_look_for_windows(-1);

        // One for the list of windows, one for the first element.
        TEST_CHECK(g_test_seam.attribute_timeouts, 2);

        // The element it stopped at is given back: only the seam's reference is left.
        int references = g_test_seam.scan_last_element ? (int) CFGetRetainCount(g_test_seam.scan_last_element) : 0;
        TEST_CHECK(references, 1);

        // Looked for again when the app is activated or the space changes.
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

TEST_FUNC(window_scan_goes_past_invalid_elements,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.scan_window_id = TEST_WINDOW_A;
        g_test_seam.scan_element_id = 100;
        g_test_seam.made_up_scan = true;
        test_look_for_windows(-1);
        TEST_CHECK(g_test_seam.scan_role_requests, 100);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);

        // The window holds one reference to the element it was found as, and gives it back when it goes.
        AXUIElementRef element = test_element_for_window(g_test_app.pid, TEST_WINDOW_A);
        TEST_APP_FREE();
        TEST_CHECK((int) CFGetRetainCount(element), 1);
    }
});

TEST_FUNC(window_scan_without_a_match_runs_to_the_end,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.made_up_scan = true;

        // One id makes no element, one makes an element that is not a window, and the rest make the same
        // element that does not exist. Each reference the scan does not give back stays on them.
        g_test_seam.scan_null_element_id = 50;
        g_test_seam.scan_other_element_id = 60;
        int references = test_scan_references();
        test_look_for_windows(-1);
        TEST_CHECK(g_test_seam.scan_role_requests, 0x7fff - 1);
        TEST_CHECK(test_scan_references() - references, 0);
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

// An app at start with a window on another space, which only the scan of element ids finds.
static bool test_app_with_a_hidden_window(void)
{
    if (!test_app()) return false;
    test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
    g_test_seam.scan_window_id = TEST_WINDOW_A;
    g_test_seam.scan_element_id = 100;
    g_test_seam.made_up_scan = true;
    return true;
}

// The first layout comes from yabairc, which starts after window_manager_begin. A full scan takes up to two
// seconds an app, so the start only queues it.
TEST_FUNC(window_scan_at_start_waits_for_the_first_layout,
{
    bool ready = test_app_with_a_hidden_window();
    TEST_CHECK(ready, true);
    if (ready) {
        test_begin();
        TEST_CHECK(test_is_tracked(), true);
        TEST_CHECK(g_test_seam.scan_role_requests, 0);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 1);

        // A space change before the scan is over looks for it too.
        TEST_CHECK(test_queue_length(), 1);

        event_loop_post(&g_event_loop, WINDOW_SCAN, NULL, 0);
        test_handle_events();
        TEST_CHECK(g_test_seam.scan_role_requests, 100);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 0);
        TEST_APP_FREE();
    }
});

// The scan runs after yabairc, so a window it finds takes the rules yabairc added, as a new window does.
TEST_FUNC(window_found_after_the_start_takes_its_rules,
{
    bool ready = test_app_with_a_hidden_window();
    TEST_CHECK(ready, true);
    if (ready) {
        test_begin();

        // manage=on takes only a standard window unless the rule names a role and a subrole, and the made up
        // window has no subrole: these match any.
        struct rule rule = {0};
        rule.effects.manage = RULE_PROP_ON;
        rule_set_flag(&rule, RULE_ROLE_VALID);
        rule_set_flag(&rule, RULE_SUBROLE_VALID);
        regcomp(&rule.role_regex, "^", REG_EXTENDED);
        regcomp(&rule.subrole_regex, "^", REG_EXTENDED);
        rule_add(&rule);

        event_loop_post(&g_event_loop, WINDOW_SCAN, NULL, 0);
        test_handle_events();

        struct window *window = window_manager_find_window(&g_window_manager, TEST_WINDOW_A);
        TEST_CHECK(window != NULL, true);
        TEST_CHECK(window && window_check_rule_flag(window, WINDOW_RULE_MANAGED), true);

        rule_remove_by_index(0);
        TEST_APP_FREE();
    }
});

// An app whose windows are all in its own list at the start leaves the other apps waiting for a refresh alone.
TEST_FUNC(window_list_complete_at_start_leaves_the_refresh_list_alone,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        static struct application lost;
        buf_push(g_window_manager.applications_to_refresh, &lost);
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_begin();
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

// A window found late is in its desktop's tree before anyone goes there, as a window of the start was once config
// layout placed it. With second_app_ends, a second app waits behind the first and terminates between two slices: the
// end of the scan comes all the same.
static bool test_late_window_lands_in_its_desktop(bool second_app_ends)
{
    if (!test_app_with_a_hidden_window()) return false;

    // A desktop that is not on screen, so that nothing is flushed to the screen. The seam lists the window on it.
    uint64_t sid = 0;
    int count = 0;
    uint64_t *list = display_space_list(display_manager_main_display_id(), &count);
    for (int i = 0; list && i < count; ++i) {
        if (space_is_user(list[i]) && !space_is_visible(list[i])) sid = list[i];
    }
    if (!sid) {
        printf("                   no desktop off screen to look in\n");
        test_app_free();
        return false;
    }

    struct view *view = space_manager_find_view(&g_space_manager, sid);
    view->layout = VIEW_BSP;
    test_begin();

    struct rule rule = {0};
    rule.effects.manage = RULE_PROP_ON;
    rule_set_flag(&rule, RULE_ROLE_VALID);
    rule_set_flag(&rule, RULE_SUBROLE_VALID);
    regcomp(&rule.role_regex, "^", REG_EXTENDED);
    regcomp(&rule.subrole_regex, "^", REG_EXTENDED);
    rule_add(&rule);

    if (second_app_ends) {
        static struct application second;
        buf_push(g_window_manager.applications_to_scan, &second);
        EVENT_HANDLER_WINDOW_SCAN(NULL, 0);                 // the first app's slice finds the window
        buf_del(g_window_manager.applications_to_scan, 0); // the second terminates, as APPLICATION_TERMINATED does
    } else {
        event_loop_post(&g_event_loop, WINDOW_SCAN, NULL, 0);
    }
    test_handle_events();

    struct window *window = window_manager_find_window(&g_window_manager, TEST_WINDOW_A);
    bool landed = window && window_manager_find_managed_window(&g_window_manager, window) == view;

    if (window && landed) {
        view_remove_window_node(view, window);
        window_manager_remove_managed_window(&g_window_manager, window->id);
    }
    view->layout = VIEW_FLOAT;
    rule_remove_by_index(0);
    return landed;
}

TEST_FUNC(window_found_late_is_in_its_desktop_before_a_visit,
{
    bool landed = test_late_window_lands_in_its_desktop(false);
    TEST_CHECK(landed, true);
    TEST_APP_FREE();
});

TEST_FUNC(window_found_late_is_in_its_desktop_when_the_last_app_ends_between_slices,
{
    bool landed = test_late_window_lands_in_its_desktop(true);
    TEST_CHECK(landed, true);
    TEST_APP_FREE();
});

// An app that terminates while its scan waits is taken off the list: it is freed.
TEST_FUNC(app_that_exits_before_its_scan_leaves_the_scan_list,
{
    bool ready = test_app_with_a_hidden_window();
    TEST_CHECK(ready, true);
    if (ready) {
        test_begin();
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 1);
        test_helper_kill();

        bool forgotten = test_run_until(^{ return (bool) (test_process() == NULL); });
        TEST_CHECK(forgotten, true);
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 0);
        TEST_APP_FREE();
    }
});

// A slice ends once its time is up, at a chunk's end, and queues the next one.
TEST_FUNC(window_scan_slice_ends_at_its_limit,
{
    bool ready = test_app_with_a_hidden_window();
    TEST_CHECK(ready, true);
    if (ready) {
        g_test_seam.scan_window_id = 0;
        g_test_seam.scan_read_delay_us = 400; // 32 reads take 12.8 ms, past the 10 ms of a slice
        test_begin();

        EVENT_HANDLER_WINDOW_SCAN(NULL, 0);
        TEST_CHECK(g_test_seam.scan_role_requests, WINDOW_SCAN_CHUNK);
        TEST_CHECK(g_event_loop.head->next != NULL && g_event_loop.head->next->type == WINDOW_SCAN, true);

        g_test_seam.scan_read_delay_us = 0;
        test_handle_events();
        TEST_CHECK(g_test_seam.scan_role_requests, WINDOW_SCAN_END);
        TEST_APP_FREE();
    }
});

// A yabairc that takes 0.3 s.
static char *g_test_yabairc[3] = { "/bin/sleep", "0.3", NULL };

// The scan waits for yabairc's shell to exit, here a shell that sleeps for 0.3 s.
TEST_FUNC(window_scan_starts_after_yabairc,
{
    static struct application queued;
    test_retry_init();
    buf_push(g_window_manager.applications_to_scan, &queued);

    pid_t pid = 0;
    extern char **environ;
    bool spawned = posix_spawn(&pid, g_test_yabairc[0], NULL, NULL, g_test_yabairc, environ) == 0;
    TEST_CHECK(spawned, true);

    if (spawned) {
        CFAbsoluteTime start = CFAbsoluteTimeGetCurrent();
        window_manager_scan_after_config(pid);

        // The main run loop only, so that the event stays queued and is not handled here.
        while (!g_event_loop.head->next && CFAbsoluteTimeGetCurrent() - start < 5.0) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
        bool posted = g_event_loop.head->next != NULL;
        double waited = CFAbsoluteTimeGetCurrent() - start;
        TEST_CHECK(posted, true);
        TEST_CHECK(waited >= 0.25, true);
        TEST_CHECK(posted && g_event_loop.head->next->type == WINDOW_SCAN, true);

        int status;
        waitpid(pid, &status, 0);
    }

    buf_free(g_window_manager.applications_to_scan);
    g_window_manager.applications_to_scan = NULL;
    test_handle_events();
});

// An app that stops answering during a slice leaves the scan there: each further read would block yabai for the
// whole messaging timeout. It stays on the refresh list, so an activation or a space change looks again.
TEST_FUNC(window_scan_leaves_an_app_that_stops_answering_in_a_slice,
{
    bool ready = test_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_begin();
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 1);

        // A scan that does not stop would take hours.
        test_continue_at_timeout(5);
        test_helper_stop();
        EVENT_HANDLER_WINDOW_SCAN(NULL, 0);

        TEST_CHECK(g_test_seam.attribute_timeouts, 1);
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 0);
        TEST_CHECK(g_event_loop.head->next == NULL, true);
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

// A scan in slices goes on behind other events, and stops at the end of the element ids.
TEST_FUNC(window_scan_in_slices_runs_to_the_end,
{
    bool ready = test_app_with_a_hidden_window();
    TEST_CHECK(ready, true);
    if (ready) {
        g_test_seam.scan_window_id = 0;
        test_begin();
        event_loop_post(&g_event_loop, WINDOW_SCAN, NULL, 0);
        test_handle_events();
        TEST_CHECK(g_test_seam.scan_role_requests, WINDOW_SCAN_END);
        TEST_CHECK(buf_len(g_window_manager.applications_to_scan), 0);

        // Looked for again when the app is activated or the space changes, as before.
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

TEST_FUNC(window_of_an_app_that_hangs_is_looked_for_later,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(-1, 1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.notification_calls, 1);
        TEST_CHECK(test_queue_length(), 1);

        // A second entry would outlive the app: only one is removed when it terminates.
        bool answers = test_helper_continue();
        TEST_CHECK(answers, true);
        test_hang_while_looking(-1, 1);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

// The app hangs between two registrations of one window.
TEST_FUNC(window_of_an_app_that_hangs_half_way_is_looked_for_later,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(-1, 2);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(g_test_seam.notification_calls, 2);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(test_queue_length(), 1);

        // The registration that worked may not stay: the window it reports is gone.
        TEST_CHECK(g_test_seam.notification_removals, 1);

        test_helper_continue();
        bool resolved = test_look_for_windows(0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

// One window is lost, and then the scan for the other one stops.
TEST_FUNC(window_scan_that_stops_after_a_lost_window_queues_once,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_B);
        test_continue_at_timeout(5);
        test_hang_while_looking(-1, 1);
        TEST_CHECK(g_test_seam.notification_timeouts, 1);
        TEST_CHECK(g_test_seam.attribute_timeouts, 1);
        TEST_CHECK(test_queue_length(), 1);
        TEST_APP_FREE();
    }
});

TEST_FUNC(window_that_can_not_be_observed_is_not_looked_for,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.notification_error = kAXErrorNotificationUnsupported;
        test_look_for_windows(-1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), false);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

TEST_FUNC(window_still_lost_keeps_being_looked_for,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(-1, 1);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        bool resolved = test_hang_while_looking(0, 1);
        TEST_CHECK(resolved, false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        resolved = test_look_for_windows(0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

// The app reports a window that yabai leaves out of the window server's list, as it does for a
// child window. Every window in that list is tracked, and still one is lost.
TEST_FUNC(window_only_the_app_reports_keeps_being_looked_for,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_B);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(-1, array_count(ax_window_notification) + 1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        bool resolved = test_hang_while_looking(0, 1);
        TEST_CHECK(resolved, false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        resolved = test_look_for_windows(0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

// The app is asked for its windows and does not answer. It has one that the window server's list
// lacks, so that list can not say that one is missing.
TEST_FUNC(window_list_that_times_out_on_a_refresh_is_read_again,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_B);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        test_hang_while_looking(-1, array_count(ax_window_notification) + 1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        test_helper_stop();
        g_test_seam.attribute_timeouts = 0;
        bool resolved = test_look_for_windows(0);
        TEST_CHECK(g_test_seam.attribute_timeouts, 1);
        TEST_CHECK(resolved, false);
        TEST_CHECK(test_queue_length(), 1);

        test_helper_continue();
        resolved = test_look_for_windows(0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

// The same at the first look. The app answers again in time for the scan, which finds every window
// in the window server's list.
TEST_FUNC(window_list_that_times_out_at_first_is_read_again,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
        test_add_window(&g_test_seam.app_windows, TEST_WINDOW_B);
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.scan_window_id = TEST_WINDOW_A;
        g_test_seam.scan_element_id = 100;
        test_continue_at_timeout(1);
        test_helper_stop();
        test_look_for_windows(-1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), false);
        TEST_CHECK(test_queue_length(), 1);

        bool resolved = test_look_for_windows(0);
        TEST_CHECK(resolved, true);
        TEST_CHECK(test_has_window(TEST_WINDOW_B), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

TEST_FUNC(app_without_a_window_list_is_not_asked_again,
{
    bool ready = test_observed_app();
    TEST_CHECK(ready, true);
    if (ready) {
        test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
        g_test_seam.window_list_error = kAXErrorAttributeUnsupported;
        g_test_seam.scan_window_id = TEST_WINDOW_A;
        g_test_seam.made_up_scan = true;
        test_look_for_windows(-1);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
        TEST_APP_FREE();
    }
});

static bool test_lose_window(void)
{
    test_add_window(&g_test_seam.app_windows, TEST_WINDOW_A);
    test_add_window(&g_test_seam.server_windows, TEST_WINDOW_A);
    test_hang_while_looking(-1, 1);
    return !test_has_window(TEST_WINDOW_A) && test_helper_continue();
}

TEST_FUNC(lost_window_is_found_when_the_app_is_activated,
{
    bool ready = test_observed_app();
    bool lost = ready && test_lose_window();
    TEST_CHECK(lost, true);
    if (lost) {
        test_front_switched();
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
    }
    if (ready) TEST_APP_FREE();
});

TEST_FUNC(lost_window_is_found_when_the_space_changes,
{
    bool ready = test_observed_app();
    bool lost = ready && test_lose_window();
    TEST_CHECK(lost, true);
    if (lost) {
        EVENT_HANDLER_SPACE_CHANGED(NULL, 0);
        TEST_CHECK(test_has_window(TEST_WINDOW_A), true);
        TEST_CHECK(test_queue_length(), 0);
    }
    if (ready) TEST_APP_FREE();
});
