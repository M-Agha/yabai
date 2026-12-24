// What the tests see and set of yabai's calls to the system. Included before the source, after
// the system headers that declare the real functions.
//
// Calls that can hang reach the real AX API, except for what a test sets here. The windows are
// made up in both places yabai asks: the ids belong to no real window, so nothing on screen is
// read or changed, and the tests hold with no window open.
#include <Carbon/Carbon.h>
#include <Cocoa/Cocoa.h>

#define TEST_MAX_WINDOWS 4

struct test_window_list
{
    int count;
    uint32_t id[TEST_MAX_WINDOWS];
};

static struct
{
    // What yabai did.
    int notification_calls;
    int notification_timeouts;
    int notification_removals;
    int attribute_timeouts;
    int scan_role_requests;
    int retry_count;
    int retry_delay_ms[16];
    int64_t dispatch_delta;

    // Events left in the queue for a process that a termination before them has freed.
    int events_of_freed_process;

    // The app hangs right before this registration, counted by notification_calls.
    int stop_at_call;
    pid_t stop_pid;

    // The app answers again after this many timeouts of an attribute.
    int continue_at_timeout;
    pid_t continue_pid;

    // Every registration, or every read of the app's list of windows, fails with this error.
    AXError notification_error;
    AXError window_list_error;

    // The windows the app reports, the ones the window server knows, and the one that only
    // the scan of element ids finds.
    struct test_window_list app_windows;
    struct test_window_list server_windows;
    uint64_t scan_element_id;
    uint32_t scan_window_id;

    // No other element of the scan exists, and the app is not asked.
    bool made_up_scan;

    // Each role read of an element that does not exist takes this long, as in a busy app.
    useconds_t scan_read_delay_us;

    // Of a made up scan: the id for which no element is made, and the id of an element that is not a window.
    uint64_t scan_null_element_id;
    uint64_t scan_other_element_id;

    // The last element that the real scan made, with a reference of its own.
    AXUIElementRef scan_last_element;

    // The frontmost app, and what happens right after yabai asked for it the next time.
    bool fake_front;
    ProcessSerialNumber front_psn;
    void (^after_front_query)(void);
} g_test_seam;

// One element for each made up window: another reference to the app's own element, so that the
// helper answers for it.
static struct
{
    AXUIElementRef ref;
    uint32_t id;
} g_test_elements[TEST_MAX_WINDOWS];

static AXUIElementRef test_element_for_window(pid_t pid, uint32_t id)
{
    for (int i = 0; i < TEST_MAX_WINDOWS; ++i) {
        if (g_test_elements[i].id == id) return g_test_elements[i].ref;
        if (g_test_elements[i].id) continue;

        g_test_elements[i].id = id;
        return g_test_elements[i].ref = AXUIElementCreateApplication(pid);
    }
    return NULL;
}

static uint32_t test_window_for_element(AXUIElementRef ref)
{
    for (int i = 0; i < TEST_MAX_WINDOWS; ++i) {
        if (ref && g_test_elements[i].ref == ref) return g_test_elements[i].id;
    }
    return 0;
}

static AXUIElementRef g_test_missing_element;
static AXUIElementRef g_test_other_element;

static void test_seam_reset(void)
{
    if (g_test_seam.scan_last_element) CFRelease(g_test_seam.scan_last_element);
    for (int i = 0; i < TEST_MAX_WINDOWS; ++i) {
        if (g_test_elements[i].ref) CFRelease(g_test_elements[i].ref);
    }
    memset(g_test_elements, 0, sizeof(g_test_elements));
    memset(&g_test_seam, 0, sizeof(g_test_seam));
}

static AXError test_AXObserverAddNotification(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *context)
{
    ++g_test_seam.notification_calls;
    if (g_test_seam.notification_error) return g_test_seam.notification_error;

    if (g_test_seam.stop_pid && g_test_seam.notification_calls == g_test_seam.stop_at_call) {
        int status;
        kill(g_test_seam.stop_pid, SIGSTOP);
        waitpid(g_test_seam.stop_pid, &status, WUNTRACED);
        g_test_seam.stop_pid = 0;
    }

    AXError result = AXObserverAddNotification(observer, element, notification, context);
    if (result == kAXErrorCannotComplete) ++g_test_seam.notification_timeouts;
    return result;
}
#define AXObserverAddNotification test_AXObserverAddNotification

static AXError test_AXObserverRemoveNotification(AXObserverRef observer, AXUIElementRef element, CFStringRef notification)
{
    ++g_test_seam.notification_removals;
    return AXObserverRemoveNotification(observer, element, notification);
}
#define AXObserverRemoveNotification test_AXObserverRemoveNotification

static AXError test_AXUIElementCopyAttributeValue(AXUIElementRef element, CFStringRef attribute, CFTypeRef *value)
{
    if (element == g_test_missing_element) {
        if (g_test_seam.scan_read_delay_us) usleep(g_test_seam.scan_read_delay_us);
        if (CFEqual(attribute, kAXRoleAttribute)) ++g_test_seam.scan_role_requests;
        return kAXErrorInvalidUIElement;
    }

    if (element == g_test_other_element) {
        if (!CFEqual(attribute, kAXRoleAttribute)) return kAXErrorAttributeUnsupported;
        ++g_test_seam.scan_role_requests;
        *value = CFRetain(kAXApplicationRole);
        return kAXErrorSuccess;
    }

    if (g_test_seam.window_list_error && CFEqual(attribute, kAXWindowsAttribute)) return g_test_seam.window_list_error;

    AXError result = AXUIElementCopyAttributeValue(element, attribute, value);
    if (result == kAXErrorCannotComplete) {
        if (++g_test_seam.attribute_timeouts == g_test_seam.continue_at_timeout) kill(g_test_seam.continue_pid, SIGCONT);
        return result;
    }

    if (g_test_seam.app_windows.count && CFEqual(attribute, kAXWindowsAttribute)) {
        if (result == kAXErrorSuccess) CFRelease(*value);
        pid_t pid = 0;
        AXUIElementGetPid(element, &pid);
        CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (int i = 0; i < g_test_seam.app_windows.count; ++i) {
            CFArrayAppendValue(list, test_element_for_window(pid, g_test_seam.app_windows.id[i]));
        }
        *value = list;
        return kAXErrorSuccess;
    }

    if (result == kAXErrorSuccess && CFEqual(attribute, kAXRoleAttribute) && test_window_for_element(element)) {
        CFRelease(*value);
        *value = CFRetain(kAXWindowRole);
    }
    return result;
}
#define AXUIElementCopyAttributeValue test_AXUIElementCopyAttributeValue

extern AXError test_real_AXUIElementGetWindow(AXUIElementRef ref, uint32_t *wid) __asm__("__AXUIElementGetWindow");
AXError test_AXUIElementGetWindow(AXUIElementRef ref, uint32_t *wid)
{
    uint32_t id = test_window_for_element(ref);
    if (!id) return test_real_AXUIElementGetWindow(ref, wid);
    *wid = id;
    return kAXErrorSuccess;
}
#define _AXUIElementGetWindow test_AXUIElementGetWindow

extern AXUIElementRef test_real_AXUIElementCreateWithRemoteToken(CFDataRef data) __asm__("__AXUIElementCreateWithRemoteToken");
AXUIElementRef test_AXUIElementCreateWithRemoteToken(CFDataRef data)
{
    pid_t pid;
    uint64_t element_id;
    memcpy(&pid, CFDataGetBytePtr(data), sizeof(pid));
    memcpy(&element_id, CFDataGetBytePtr(data) + 0xc, sizeof(element_id));
    if (g_test_seam.scan_window_id && element_id == g_test_seam.scan_element_id) return CFRetain(test_element_for_window(pid, g_test_seam.scan_window_id));
    if (!g_test_seam.made_up_scan) {
        AXUIElementRef element = test_real_AXUIElementCreateWithRemoteToken(data);
        if (g_test_seam.scan_last_element) CFRelease(g_test_seam.scan_last_element);
        g_test_seam.scan_last_element = element ? CFRetain(element) : NULL;
        return element;
    }

    if (g_test_seam.scan_null_element_id && element_id == g_test_seam.scan_null_element_id) return NULL;

    if (g_test_seam.scan_other_element_id && element_id == g_test_seam.scan_other_element_id) {
        if (!g_test_other_element) g_test_other_element = test_real_AXUIElementCreateWithRemoteToken(data);
        return CFRetain(g_test_other_element);
    }

    if (!g_test_missing_element) g_test_missing_element = test_real_AXUIElementCreateWithRemoteToken(data);
    return CFRetain(g_test_missing_element);
}

// The references to the made up elements of the scan, besides the seam's own.
static int test_scan_references(void)
{
    int references = 0;
    if (g_test_missing_element) references += (int) CFGetRetainCount(g_test_missing_element) - 1;
    if (g_test_other_element)   references += (int) CFGetRetainCount(g_test_other_element) - 1;
    return references;
}
#define _AXUIElementCreateWithRemoteToken test_AXUIElementCreateWithRemoteToken

// The window server's list. A query of it is the list itself, with every window in it an
// ordinary one.
static int g_test_iterator;

extern CFArrayRef test_real_SLSCopyWindows(int cid, uint32_t owner, CFArrayRef spaces, uint32_t options, uint64_t *set_tags, uint64_t *clear_tags) __asm__("_SLSCopyWindowsWithOptionsAndTags");
CFArrayRef test_SLSCopyWindows(int cid, uint32_t owner, CFArrayRef spaces, uint32_t options, uint64_t *set_tags, uint64_t *clear_tags)
{
    if (!g_test_seam.server_windows.count) return test_real_SLSCopyWindows(cid, owner, spaces, options, set_tags, clear_tags);

    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int i = 0; i < g_test_seam.server_windows.count; ++i) {
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &g_test_seam.server_windows.id[i]);
        CFArrayAppendValue(list, number);
        CFRelease(number);
    }
    return list;
}
#define SLSCopyWindowsWithOptionsAndTags test_SLSCopyWindows

extern CFTypeRef test_real_SLSWindowQueryWindows(int cid, CFArrayRef windows, int count) __asm__("_SLSWindowQueryWindows");
CFTypeRef test_SLSWindowQueryWindows(int cid, CFArrayRef windows, int count)
{
    return g_test_seam.server_windows.count ? CFRetain(windows) : test_real_SLSWindowQueryWindows(cid, windows, count);
}
#define SLSWindowQueryWindows test_SLSWindowQueryWindows

extern CFTypeRef test_real_SLSWindowQueryResultCopyWindows(CFTypeRef query) __asm__("_SLSWindowQueryResultCopyWindows");
CFTypeRef test_SLSWindowQueryResultCopyWindows(CFTypeRef query)
{
    g_test_iterator = -1;
    return g_test_seam.server_windows.count ? CFRetain(query) : test_real_SLSWindowQueryResultCopyWindows(query);
}
#define SLSWindowQueryResultCopyWindows test_SLSWindowQueryResultCopyWindows

extern bool test_real_SLSWindowIteratorAdvance(CFTypeRef iterator) __asm__("_SLSWindowIteratorAdvance");
bool test_SLSWindowIteratorAdvance(CFTypeRef iterator)
{
    return g_test_seam.server_windows.count ? ++g_test_iterator < CFArrayGetCount(iterator) : test_real_SLSWindowIteratorAdvance(iterator);
}
#define SLSWindowIteratorAdvance test_SLSWindowIteratorAdvance

extern uint32_t test_real_SLSWindowIteratorGetWindowID(CFTypeRef iterator) __asm__("_SLSWindowIteratorGetWindowID");
uint32_t test_SLSWindowIteratorGetWindowID(CFTypeRef iterator)
{
    if (!g_test_seam.server_windows.count) return test_real_SLSWindowIteratorGetWindowID(iterator);
    uint32_t id = 0;
    CFNumberGetValue(CFArrayGetValueAtIndex(iterator, g_test_iterator), kCFNumberSInt32Type, &id);
    return id;
}
#define SLSWindowIteratorGetWindowID test_SLSWindowIteratorGetWindowID

#define TEST_ITERATOR_VALUE(type, name, value) \
    extern type test_real_##name(CFTypeRef iterator) __asm__("_" #name); \
    type test_##name(CFTypeRef iterator) { return g_test_seam.server_windows.count ? (type) (value) : test_real_##name(iterator); }
TEST_ITERATOR_VALUE(int, SLSWindowIteratorGetCount, CFArrayGetCount(iterator))
TEST_ITERATOR_VALUE(uint32_t, SLSWindowIteratorGetParentID, 0)
TEST_ITERATOR_VALUE(uint64_t, SLSWindowIteratorGetTags, 0x1)
TEST_ITERATOR_VALUE(uint64_t, SLSWindowIteratorGetAttributes, 0x2)
TEST_ITERATOR_VALUE(int, SLSWindowIteratorGetLevel, 0)
#define SLSWindowIteratorGetCount      test_SLSWindowIteratorGetCount
#define SLSWindowIteratorGetParentID   test_SLSWindowIteratorGetParentID
#define SLSWindowIteratorGetTags       test_SLSWindowIteratorGetTags
#define SLSWindowIteratorGetAttributes test_SLSWindowIteratorGetAttributes
#define SLSWindowIteratorGetLevel      test_SLSWindowIteratorGetLevel

// A test must not bring an app to the front, so it says which one is.
extern OSStatus test_real_SLPSGetFrontProcess(ProcessSerialNumber *psn) __asm__("__SLPSGetFrontProcess");
OSStatus test_SLPSGetFrontProcess(ProcessSerialNumber *psn)
{
    if (!g_test_seam.fake_front) return test_real_SLPSGetFrontProcess(psn);
    *psn = g_test_seam.front_psn;

    void (^after)(void) = g_test_seam.after_front_query;
    g_test_seam.after_front_query = NULL;
    if (after) after();
    return noErr;
}
#define _SLPSGetFrontProcess test_SLPSGetFrontProcess

// Every retry is really scheduled; its delay is written down.
static void test_did_schedule(void)
{
    if (g_test_seam.retry_count < 16) g_test_seam.retry_delay_ms[g_test_seam.retry_count] = (int) (g_test_seam.dispatch_delta / NSEC_PER_MSEC);
    ++g_test_seam.retry_count;
}
#define dispatch_time(when, delta) dispatch_time(when, g_test_seam.dispatch_delta = (delta))
#define dispatch_after(...) (dispatch_after(__VA_ARGS__), test_did_schedule())
