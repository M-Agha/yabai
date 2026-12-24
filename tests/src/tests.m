unsigned char __src_osax_payload[1];
unsigned int __src_osax_payload_len;
unsigned char __src_osax_loader[1];
unsigned int __src_osax_loader_len;

#include "ax_seam.h"
#include "../../src/manifest.m"

#define TEST_SIG(name) bool test_##name(void)
typedef TEST_SIG(function);

#define TEST_FUNC(name, code) static TEST_SIG(name) { char *test_name = #name; bool result = true; {code} return result; }
#define TEST_CHECK(r, e) if ((r) != (e)) { printf("                   \e[1;33m%s\e[m\e[1;31m#%d %s == %s\e[m \e[1;31m(%d == %d)\e[m\n", test_name, __LINE__, #r, #e, r, e); result = false; }

#include "area.c"
#include "space_gesture.c"
#include "window_ordered.c"
#include "sa_focus_result.c"
#include "mission_control_overlay.c"
#include "application_retry.c"
#include "service_plist.c"

#define TEST_ENTRY(name) { #name, test_##name },
#define TEST_LIST                                              \
    TEST_ENTRY(display_area_is_in_direction)                   \
    TEST_ENTRY(closest_display_in_direction)                    \
    TEST_ENTRY(space_gesture_encoding)                          \
    TEST_ENTRY(space_gesture_invalid_request)                   \
    TEST_ENTRY(window_ordered_out_leaves_the_tree)              \
    TEST_ENTRY(window_ordered_out_stays_unmanaged)              \
    TEST_ENTRY(window_ordered_in_is_tiled_again)                \
    TEST_ENTRY(window_ordered_in_keeps_float)                   \
    TEST_ENTRY(window_reordered_stays_tiled)                    \
    TEST_ENTRY(window_visible_event_while_still_ordered_out)    \
    TEST_ENTRY(sa_space_focus_reports_payload_result)           \
    TEST_ENTRY(sa_other_requests_need_no_result)                \
    TEST_ENTRY(sa_space_move_needs_a_payload_that_can_move)     \
    TEST_ENTRY(sa_space_move_index_puts_the_space_after_its_anchor) \
    TEST_ENTRY(sa_payload_can_move_a_space_only_with_its_function) \
    TEST_ENTRY(sa_space_move_that_did_not_happen_fails)         \
    TEST_ENTRY(sa_space_swap_that_did_not_happen_fails)         \
    TEST_ENTRY(sa_space_sent_to_a_display_that_did_not_get_it_fails) \
    TEST_ENTRY(sa_dock_list_is_read_again_only_through_its_selector) \
    TEST_ENTRY(sa_dock_list_is_read_again_once_after_the_move_is_applied) \
    TEST_ENTRY(mission_control_overlay_on_macos27)              \
    TEST_ENTRY(mission_control_exit_waits_for_the_grace_period) \
    TEST_ENTRY(app_that_answers_at_start_has_its_windows) \
    TEST_ENTRY(busy_app_at_start_is_tracked_once_it_answers) \
    TEST_ENTRY(busy_launched_app_is_tracked_once_it_answers) \
    TEST_ENTRY(busy_front_app_at_start_gets_the_focus) \
    TEST_ENTRY(busy_front_app_left_by_then_gets_no_focus) \
    TEST_ENTRY(front_app_with_no_lost_event_gets_no_replay) \
    TEST_ENTRY(front_app_that_exits_during_its_launch_is_not_used_again) \
    TEST_ENTRY(newer_front_switch_during_a_launch_wins) \
    TEST_ENTRY(busy_app_that_exits_is_not_tried_again) \
    TEST_ENTRY(retry_delay_grows_with_each_timeout) \
    TEST_ENTRY(retry_goes_on_at_the_longest_delay) \
    TEST_ENTRY(retry_delay_stays_short_after_a_fast_failure) \
    TEST_ENTRY(app_that_can_not_be_observed_is_not_retried) \
    TEST_ENTRY(app_that_hangs_half_way_is_retried) \
    TEST_ENTRY(window_scan_stops_when_the_app_stops_answering) \
    TEST_ENTRY(window_scan_goes_past_invalid_elements) \
    TEST_ENTRY(window_scan_without_a_match_runs_to_the_end) \
    TEST_ENTRY(window_scan_at_start_waits_for_the_first_layout) \
    TEST_ENTRY(window_found_after_the_start_takes_its_rules) \
    TEST_ENTRY(window_scan_in_slices_runs_to_the_end) \
    TEST_ENTRY(window_scan_leaves_an_app_that_stops_answering_in_a_slice) \
    TEST_ENTRY(window_list_complete_at_start_leaves_the_refresh_list_alone) \
    TEST_ENTRY(window_found_late_is_in_its_desktop_before_a_visit) \
    TEST_ENTRY(window_found_late_is_in_its_desktop_when_the_last_app_ends_between_slices) \
    TEST_ENTRY(app_that_exits_before_its_scan_leaves_the_scan_list) \
    TEST_ENTRY(window_scan_slice_ends_at_its_limit) \
    TEST_ENTRY(window_scan_starts_after_yabairc) \
    TEST_ENTRY(window_of_an_app_that_hangs_is_looked_for_later) \
    TEST_ENTRY(window_of_an_app_that_hangs_half_way_is_looked_for_later) \
    TEST_ENTRY(window_scan_that_stops_after_a_lost_window_queues_once) \
    TEST_ENTRY(window_that_can_not_be_observed_is_not_looked_for) \
    TEST_ENTRY(window_still_lost_keeps_being_looked_for) \
    TEST_ENTRY(window_only_the_app_reports_keeps_being_looked_for) \
    TEST_ENTRY(window_list_that_times_out_on_a_refresh_is_read_again) \
    TEST_ENTRY(window_list_that_times_out_at_first_is_read_again) \
    TEST_ENTRY(app_without_a_window_list_is_not_asked_again) \
    TEST_ENTRY(lost_window_is_found_when_the_app_is_activated) \
    TEST_ENTRY(lost_window_is_found_when_the_space_changes) \
    TEST_ENTRY(service_plist_restarts_within_two_seconds)

static struct {
    char *name;
    test_function *func;
} tests[] = {
    TEST_LIST
};

int main(int argc, char **argv)
{
    if (argc == 2) return test_helper_main(argv[1]);

    int succeeded = 0;
    int failed = 0;
    int total = array_count(tests);
    printf("\e[1;34m -- Running %d tests\e[m\n\n", total);

    uint64_t cpu_freq  = read_cpu_freq();
    uint64_t begin_tsc = read_cpu_timer();

    for (int i = 0; i < total; ++i) {
        uint64_t tsc = read_cpu_timer();
        bool result = tests[i].func();
        double ms_elapsed = 1000.0 * (double)(read_cpu_timer() - tsc) / (double)cpu_freq;

        printf("(%0.4fms) %s \e[1;33m%s\e[m\n", ms_elapsed, result ? "\e[1;32msuccess\e[m" : " \e[1;31mfailed\e[m", tests[i].name);
        if (result) ++succeeded; else ++failed;
    }

    double ms_elapsed = 1000.0 * (double)(read_cpu_timer() - begin_tsc) / (double)cpu_freq;
    printf("\n\e[1;34m -- Completed (%0.4fms)\e[m\n", ms_elapsed);
    printf("\t%d \e[1;32msucceeded\e[m\n", succeeded);
    printf("\t%d \e[1;31mfailed\e[m\n", failed);
    printf("\t%d \e[1;33mtotal\e[m\n", total);

    return total == succeeded ? EXIT_SUCCESS : EXIT_FAILURE;
}
