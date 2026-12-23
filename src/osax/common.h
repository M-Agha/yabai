#ifndef SA_COMMON_H
#define SA_COMMON_H

#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>

#define SA_SOCKET_PATH_FMT "/tmp/yabai-sa_%s.socket"
#define SA_SOCKET_BUFF_LEN 0x1000

#define OSAX_VERSION                "2.1.36"

#define OSAX_ATTRIB_DOCK_SPACES     0x01
#define OSAX_ATTRIB_DPPM            0x02
#define OSAX_ATTRIB_ADD_SPACE       0x04
#define OSAX_ATTRIB_REM_SPACE       0x08
#define OSAX_ATTRIB_MOV_SPACE       0x10
#define OSAX_ATTRIB_SET_WINDOW      0x20
#define OSAX_ATTRIB_ANIM_TIME       0x40

//
// NOTE: From macOS 27.2 the Dock moves a space itself through SkyLight's SLSMoveManagedSpaceToDisplayIndex
// (it has no DPDesktopPictureManager left, and the routine the older pattern matched is gone), so the payload
// can move one when that symbol resolves. Below 27.2 it needs the Dock's own routine.
//

static inline bool osax_can_move_space(bool by_display_index, bool has_display_index_fn, bool has_move_space_fn)
{
    return by_display_index ? has_display_index_fn : has_move_space_fn;
}

//
// NOTE: The Dock keeps its own list of a display's spaces, which Mission Control and the space switch read. Its own
// move puts the space into that list before it calls SkyLight; a move through SkyLight alone does not, so the Dock
// reads its list again from the server. -[Spaces refreshSpacesIfNeeded] (macOS 27.2.1) copies the server's list,
// compares it with its own and rebuilds only when they differ; nothing in the Dock or the system calls it. The Dock
// runs the same rebuild after its own space animations, on the main thread, and skips it while a space switch is under
// way (anySwitchingOccurring), so this does too. The rebuild replaces the Dock's space objects, none of which the
// payload keeps across calls, and shows each display's current space as the server has it. A Dock without the
// selector makes this a no-op.
//

static inline bool osax_refresh_dock_spaces(id dock_spaces)
{
    if (dock_spaces == nil) return false;
    if (![dock_spaces respondsToSelector:@selector(refreshSpacesIfNeeded)]) return false;

    if ([dock_spaces respondsToSelector:@selector(anySwitchingOccurring)] &&
        ((BOOL (*)(id, SEL)) objc_msgSend)(dock_spaces, @selector(anySwitchingOccurring))) {
        return false;
    }

    ((void (*)(id, SEL)) objc_msgSend)(dock_spaces, @selector(refreshSpacesIfNeeded));
    return true;
}

//
// NOTE: SkyLight sends the move without waiting for a reply. A call that does wait, on the same connection, returns
// only once the server has handled the move too, so the Dock then reads the new order, and so does the client after the
// payload answers. on_main runs a block on the Dock's main thread.
//

typedef CGError (*osax_move_space_to_display_index_fn)(int cid, uint64_t sid, CFStringRef display_uuid, uint32_t index);
typedef CFStringRef (*osax_copy_display_for_space_fn)(int cid, uint64_t sid);

static inline void osax_move_space_to_display_index(int cid, uint64_t sid, CFStringRef display_uuid, uint32_t index, id dock_spaces,
                                                    osax_move_space_to_display_index_fn move, osax_copy_display_for_space_fn copy_display,
                                                    void (^on_main)(void (^)(void)))
{
    on_main(^{ move(cid, sid, display_uuid, index); });

    CFStringRef applied_uuid = copy_display(cid, sid);
    if (applied_uuid) CFRelease(applied_uuid);

    on_main(^{ osax_refresh_dock_spaces(dock_spaces); });
}

#define OSAX_ATTRIB_ALL             (OSAX_ATTRIB_DOCK_SPACES | \
                                     OSAX_ATTRIB_DPPM | \
                                     OSAX_ATTRIB_ADD_SPACE | \
                                     OSAX_ATTRIB_REM_SPACE | \
                                     OSAX_ATTRIB_MOV_SPACE | \
                                     OSAX_ATTRIB_SET_WINDOW | \
                                     OSAX_ATTRIB_ANIM_TIME)

enum sa_opcode
{
    SA_OPCODE_HANDSHAKE             = 0x01,
    SA_OPCODE_SPACE_FOCUS           = 0x02,
    SA_OPCODE_SPACE_CREATE          = 0x03,
    SA_OPCODE_SPACE_DESTROY         = 0x04,
    SA_OPCODE_SPACE_MOVE            = 0x05,
    SA_OPCODE_WINDOW_MOVE           = 0x06,
    SA_OPCODE_WINDOW_OPACITY        = 0x07,
    SA_OPCODE_WINDOW_OPACITY_FADE   = 0x08,
    SA_OPCODE_WINDOW_LAYER          = 0x09,
    SA_OPCODE_WINDOW_STICKY         = 0x0A,
    SA_OPCODE_WINDOW_SHADOW         = 0x0B,
    SA_OPCODE_WINDOW_FOCUS          = 0x0C,
    SA_OPCODE_WINDOW_SCALE          = 0x0D,
    SA_OPCODE_WINDOW_SWAP_PROXY_IN  = 0x0E,
    SA_OPCODE_WINDOW_SWAP_PROXY_OUT = 0x0F,
    SA_OPCODE_WINDOW_ORDER          = 0x10,
    SA_OPCODE_WINDOW_ORDER_IN       = 0x11,
    SA_OPCODE_WINDOW_LIST_TO_SPACE  = 0x12,
    SA_OPCODE_WINDOW_TO_SPACE       = 0x13,
    SA_OPCODE_SPACE_MOVE_TO_INDEX   = 0x14,
};

#endif
