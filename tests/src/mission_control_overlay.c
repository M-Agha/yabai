static CFDictionaryRef test_window_info(const char *owner, int layer)
{
    CFStringRef owner_ref = CFStringCreateWithCString(NULL, owner, kCFStringEncodingUTF8);
    CFNumberRef layer_ref = CFNumberCreate(NULL, kCFNumberIntType, &layer);

    const void *keys[] = { kCGWindowOwnerName, kCGWindowLayer };
    const void *values[] = { owner_ref, layer_ref };
    CFDictionaryRef result = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    CFRelease(owner_ref);
    CFRelease(layer_ref);
    return result;
}

static bool test_overlay_in(const char *owner, int layer)
{
    CFDictionaryRef window = test_window_info(owner, layer);
    CFArrayRef window_list = CFArrayCreate(NULL, (const void **) &window, 1, &kCFTypeArrayCallBacks);

    bool result = mission_control_overlay_in_window_list(window_list);

    CFRelease(window_list);
    CFRelease(window);
    return result;
}

TEST_FUNC(mission_control_overlay_on_macos27,
{
    TEST_CHECK(test_overlay_in("WindowManager", 18), true);
    TEST_CHECK(test_overlay_in("WindowManager", 16), true);
    TEST_CHECK(test_overlay_in("WindowManager", 19), true);
    TEST_CHECK(test_overlay_in("Dock", 18), true);

    // NOTE: WindowManager's desktop window, the one it shows on macOS 27.0.1 with Mission Control closed.
    TEST_CHECK(test_overlay_in("WindowManager", -2147483624), false);
    TEST_CHECK(test_overlay_in("WindowManager", 20), false);
    TEST_CHECK(test_overlay_in("Dock", 20), false);
    TEST_CHECK(test_overlay_in("Finder", 18), false);

    CFArrayRef empty = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
    TEST_CHECK(mission_control_overlay_in_window_list(empty), false);
    CFRelease(empty);
});

TEST_FUNC(mission_control_exit_waits_for_the_grace_period,
{
    uint64_t ms = 1000000ULL;
    uint64_t t0 = 1000 * ms;
    uint64_t absent_since = 0;

    TEST_CHECK(mission_control_overlay_has_closed(true, t0, &absent_since), false);
    TEST_CHECK(absent_since == 0, true);

    TEST_CHECK(mission_control_overlay_has_closed(false, t0, &absent_since), false);
    TEST_CHECK(mission_control_overlay_has_closed(false, t0 + 100 * ms, &absent_since), false);

    // NOTE: The overlay comes back within the grace period: Mission Control is still open.
    TEST_CHECK(mission_control_overlay_has_closed(true, t0 + 120 * ms, &absent_since), false);
    TEST_CHECK(absent_since == 0, true);

    TEST_CHECK(mission_control_overlay_has_closed(false, t0 + 200 * ms, &absent_since), false);
    TEST_CHECK(mission_control_overlay_has_closed(false, t0 + 349 * ms, &absent_since), false);
    TEST_CHECK(mission_control_overlay_has_closed(false, t0 + 350 * ms, &absent_since), true);
    TEST_CHECK(absent_since == 0, true);
});
