// The service file that --install-service writes. Without a ThrottleInterval, launchd holds a
// restart back until yabai ran for ten seconds, so a second restart soon after a first one waits.
//
// The file is made in memory and parsed as launchd would read it; none is written or loaded.
static CFTypeRef test_service_plist_value(CFStringRef key)
{
    int length;
    char *plist = populate_plist(&length);
    CFDataRef data = CFDataCreate(NULL, (const UInt8 *) plist, length);
    CFPropertyListRef dict = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    free(plist);

    CFTypeRef value = NULL;
    if (dict && CFGetTypeID(dict) == CFDictionaryGetTypeID()) {
        value = CFDictionaryGetValue(dict, key);
        if (value) CFRetain(value);
    }
    if (dict) CFRelease(dict);
    return value;
}

TEST_FUNC(service_plist_restarts_within_two_seconds,
{
    CFTypeRef label = test_service_plist_value(CFSTR("Label"));
    TEST_CHECK(label && CFEqual(label, CFSTR(_NAME_YABAI_PLIST)), true);

    int interval = -1;
    CFTypeRef value = test_service_plist_value(CFSTR("ThrottleInterval"));
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &interval);
    TEST_CHECK(interval, 2);

    if (label) CFRelease(label);
    if (value) CFRelease(value);
});
