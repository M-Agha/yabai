// What the tests see of yabai's calls to the system. Every AX call still reaches the real
// API; the wrappers count it. Included before the source, after the system headers that
// declare the real functions.
#include <Carbon/Carbon.h>
#include <Cocoa/Cocoa.h>

static struct
{
    int notification_calls;
    int notification_timeouts;
    int attribute_calls;
    int attribute_timeouts;
    pid_t continue_pid;
    pid_t stop_pid;
    int fake_window_count;
    int fake_window_index;
    int64_t dispatch_delay;
    bool fake_front;
    ProcessSerialNumber front_psn;
} g_test_seam;

// The ids of the made up windows. No real window has them.
#define TEST_FAKE_WINDOW_ID 0x7fff0000

// stop_pid hangs the app at the moment yabai starts to observe one of its windows.
static AXError test_AXObserverAddNotification(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *context)
{
    if (g_test_seam.stop_pid && CFEqual(notification, kAXUIElementDestroyedNotification)) {
        int status;
        kill(g_test_seam.stop_pid, SIGSTOP);
        waitpid(g_test_seam.stop_pid, &status, WUNTRACED);
        g_test_seam.stop_pid = 0;
    }

    AXError result = AXObserverAddNotification(observer, element, notification, context);
    ++g_test_seam.notification_calls;
    if (result == kAXErrorCannotComplete) ++g_test_seam.notification_timeouts;
    return result;
}
#define AXObserverAddNotification test_AXObserverAddNotification

// continue_pid ends a scan that does not stop by itself: it would take hours.
// fake_window_count says how many windows the app has, with the app's own element for each.
static AXError test_AXUIElementCopyAttributeValue(AXUIElementRef element, CFStringRef attribute, CFTypeRef *value)
{
    if (g_test_seam.fake_window_count && CFEqual(attribute, kAXWindowsAttribute)) {
        CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (int i = 0; i < g_test_seam.fake_window_count; ++i) CFArrayAppendValue(list, element);
        g_test_seam.fake_window_index = 0;
        *value = list;
        return kAXErrorSuccess;
    }

    AXError result = AXUIElementCopyAttributeValue(element, attribute, value);
    ++g_test_seam.attribute_calls;
    if (result == kAXErrorCannotComplete && ++g_test_seam.attribute_timeouts == 5 && g_test_seam.continue_pid) {
        kill(g_test_seam.continue_pid, SIGCONT);
    }
    return result;
}
#define AXUIElementCopyAttributeValue test_AXUIElementCopyAttributeValue

extern AXError test_real_AXUIElementGetWindow(AXUIElementRef ref, uint32_t *wid) __asm__("__AXUIElementGetWindow");
AXError test_AXUIElementGetWindow(AXUIElementRef ref, uint32_t *wid)
{
    if (!g_test_seam.fake_window_count) return test_real_AXUIElementGetWindow(ref, wid);
    *wid = TEST_FAKE_WINDOW_ID + g_test_seam.fake_window_index++;
    return kAXErrorSuccess;
}
#define _AXUIElementGetWindow test_AXUIElementGetWindow

// A test must not bring an app to the front, so it says which one is.
extern OSStatus test_real_SLPSGetFrontProcess(ProcessSerialNumber *psn) __asm__("__SLPSGetFrontProcess");
OSStatus test_SLPSGetFrontProcess(ProcessSerialNumber *psn)
{
    if (!g_test_seam.fake_front) return test_real_SLPSGetFrontProcess(psn);
    *psn = g_test_seam.front_psn;
    return noErr;
}
#define _SLPSGetFrontProcess test_SLPSGetFrontProcess

#define dispatch_time(when, delta) dispatch_time(when, g_test_seam.dispatch_delay = (delta))
