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
    int64_t dispatch_delay;
    bool fake_front;
    ProcessSerialNumber front_psn;
} g_test_seam;

static AXError test_AXObserverAddNotification(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *context)
{
    AXError result = AXObserverAddNotification(observer, element, notification, context);
    ++g_test_seam.notification_calls;
    if (result == kAXErrorCannotComplete) ++g_test_seam.notification_timeouts;
    return result;
}
#define AXObserverAddNotification test_AXObserverAddNotification

// continue_pid ends a scan that does not stop by itself: it would take hours.
static AXError test_AXUIElementCopyAttributeValue(AXUIElementRef element, CFStringRef attribute, CFTypeRef *value)
{
    AXError result = AXUIElementCopyAttributeValue(element, attribute, value);
    ++g_test_seam.attribute_calls;
    if (result == kAXErrorCannotComplete && ++g_test_seam.attribute_timeouts == 5 && g_test_seam.continue_pid) {
        kill(g_test_seam.continue_pid, SIGCONT);
    }
    return result;
}
#define AXUIElementCopyAttributeValue test_AXUIElementCopyAttributeValue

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
