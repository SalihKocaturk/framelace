// Frame generation pacing and measurement for QmlMainWindow.
//
// Moved here unchanged from qmlmainwindow.cpp so the frame gen code sits in one
// place. These are still QmlMainWindow members (state in qmlmainwindow.h, the
// "Frame generation" fields); render() and the session code call them.

#include "qmlmainwindow.h"

#include "chiaki/time.h"
#include "frameinterpolator.h"
#ifdef Q_OS_MACOS
#include "macVsync.h"
#endif
#ifdef Q_OS_WIN
#include "winVsync.h"
#endif

#define PL_LIBAV_IMPLEMENTATION 0 // the implementation is in libav_impl.c
#include <libplacebo/utils/libav.h>

#include <QDebug>
#include <QtGlobal>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

void QmlMainWindow::fgReset()
{
    pl_gpu gpu = placeboGpu();
    for (auto &q : fg_queue)
        pl_unmap_avframe(gpu, &q.frame);
    fg_queue.clear();
    pl_unmap_avframe(gpu, &fg_pending_real);
    fg_pending_real = {};
    fg_has_pending_real = false;
    fg_mids_left = 0;
    fg_mid_index = 0;
    pl_unmap_avframe(gpu, &fg_shown);
    fg_shown = {};
    fg_showing_mid = false;
    fg_last_due_us = 0;
    fg_last_frame_us = 0;
    fg_tick_scheduled_us = 0;
    fg_shown_due_us = 0;
    fg_lag_ema_us = 0.0;
    fg_drain = false;
    fg_next_slot_us = 0;
    fg_behind = 0;
    fg_push_unshown = 0;
    fg_hold_until_us = 0;
    fg_hold_in_us = 0;
    fg_src_lat_n = 0;
    fg_src_prev_us = 0;
    fg_src_slip_until_us = 0;
    fg_slip_slack_us = 0;
    if (frame_interp)
        frame_interp->reset();
    fg_win_start_us = 0;
    fg_win_mid = fg_win_real = 0;
    fg_output_fps.store(0.0, std::memory_order_release);
    fg_mid_fps.store(0.0, std::memory_order_release);
    emit frameGenStatsChanged();
}

void QmlMainWindow::fgUpdateOverlayStats(qint64 now_us)
{
    if (fg_win_start_us == 0) {
        fg_win_start_us = now_us;
        return;
    }
    const qint64 elapsed_us = now_us - fg_win_start_us;
    if (elapsed_us < 1000000)
        return;
    const double secs = elapsed_us / 1e6;
    fg_output_fps.store((fg_win_mid + fg_win_real) / secs, std::memory_order_release);
    fg_mid_fps.store(fg_win_mid / secs, std::memory_order_release);
    fg_generated_total.fetch_add(fg_win_mid, std::memory_order_acq_rel);
    fg_win_mid = fg_win_real = 0;
    fg_win_start_us = now_us;
    emit frameGenStatsChanged(); // queued to the stats overlay on the GUI thread
}

// Capture card: the time to pace a frame by. The device stamps frames on an
// exact 60 Hz grid, but they reach the render thread after a delay that varies
// by several ms (decode, conversion, three thread hops). Pacing by arrival
// turned that into early/late frames, drained generated frames and resyncs.
// Instead take the stamp plus a delay nearly every recent frame stayed under
// (second largest of the last 64): steady times, a few ms of added latency.
qint64 QmlMainWindow::fgCaptureTime(qint64 src_us, qint64 now_us)
{
    const qint64 lat = now_us - src_us;
    if (lat < 0 || lat > 200000) {
        fg_src_lat_n = 0; // clock jump or restarted device
        fg_src_prev_us = 0;
        fg_slip_slack_us = 0;
        return now_us;
    }
    fg_src_lat_us[fg_src_lat_n % fg_src_lat_us.size()] = lat;
    fg_src_lat_n++;
    const size_t n = qMin<size_t>(fg_src_lat_n, fg_src_lat_us.size());
    qint64 top = 0, second = 0;
    for (size_t i = 0; i < n; i++) {
        const qint64 v = fg_src_lat_us[i];
        if (v > top) {
            second = top;
            top = v;
        } else if (v > second) {
            second = v;
        }
    }
    const qint64 delay = n >= 8 ? second : top;
    // A source whose cadence slips (a frame shown three times on the 60 Hz
    // signal, the next one once: OBS does it about twice a second) sends a
    // frame one tick late. With no slack (2x on a 60 Hz screen) it misses its
    // slot and the picture stutters, and the drain that follows the early
    // frame after it costs another stutter. After a slip, let the slot
    // timeline stay one tick (half a stream frame) behind for a few seconds:
    // late frames then still make their slot. A clean source never pays it.
    const qint64 stream_us = static_cast<qint64>(fg_interval_ms * 1000.0);
    if (fg_src_prev_us > 0 && src_us - fg_src_prev_us > stream_us * 5 / 4 && src_us - fg_src_prev_us < 250000) {
        fg_stat_src_slips++;
        fg_src_slip_until_us = src_us + 5000000;
    }
    fg_src_prev_us = src_us;
    fg_slip_slack_us = src_us < fg_src_slip_until_us ? stream_us / 2 : 0;
    return qMax(src_us + delay, now_us);
}

void QmlMainWindow::fgPushFrame(const struct pl_frame &frame, qint64 now_us, qint64 in_us)
{
    bool catch_up = false;
    if (fg_last_frame_us > 0) {
        const double dt_ms = (now_us - fg_last_frame_us) / 1000.0;
        if (dt_ms > 5.0 && dt_ms < 100.0)
            fg_interval_ms = fg_interval_ms * 0.95 + dt_ms * 0.05;
        // Real frames that did not arrive in their slot (PS5 / network side).
        const double stream_ms = stream_configured_frame_interval_ms > 0.0 ? stream_configured_frame_interval_ms : 33.333;
        if (dt_ms >= stream_ms * 1.5 && dt_ms < 250.0)
            fg_stat_stream_lost += static_cast<quint64>(std::lround(dt_ms / stream_ms)) - 1;
#ifdef Q_OS_WIN
        // Input holes: the console's frames sometimes reach the decoder 90-140 ms
        // late and then arrive in a burst (measured; pings clean, decode 0.3 ms).
        // Played at the normal pace the burst left the picture ~100 ms behind
        // until a drain or resync skipped frames later: a second hitch. Instead,
        // when a frame arrives far too early right after a hole while an older one
        // is still queued, drop the queued frames and show the newest one at once:
        // one jump, latency back to normal straight away.
        if (dt_ms >= stream_ms * 1.5 && dt_ms < 250.0)
            fg_hole_until_us = now_us + 300000;
        catch_up = now_us < fg_hole_until_us && dt_ms < stream_ms * 0.4 && !fg_queue.empty();
#endif
    }
    fg_last_frame_us = now_us;
    if (catch_up) {
        for (auto &q : fg_queue) {
            pl_unmap_avframe(placeboGpu(), &q.frame);
            fg_stat_skipped++;
        }
        fg_queue.clear();
        fg_next_slot_us = 0;
        fg_last_due_us = 0;
        fg_behind = 0;
        fg_drain = true; // show this frame without a generated frame before it
        fg_stat_catch_up++;
    }

    const qint64 interval_us = static_cast<qint64>(fg_interval_ms * 1000.0);
    qint64 due = now_us + fg_buffer_us;
    bool vs_pacing = false;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    int64_t vb = 0, per = 0;
#ifdef Q_OS_MACOS
    vs_pacing = present_vsync_enabled && macVsyncGet(&vb, &per);
#else
    vs_pacing = present_vsync_enabled && render_backend == RenderBackend::Vulkan && winVsyncGet(&vb, &per);
#endif
#endif
    // Safety net: frames keep arriving but none reaches the screen (each is
    // dropped by the queue limit before it is due). Restart the timeline.
    if (++fg_push_unshown > 4) {
        qCInfo(chiakiGui).noquote() << QStringLiteral("[framegen] resync: %1 frames arrived without one shown").arg(fg_push_unshown - 1);
        for (auto &q : fg_queue) {
            pl_unmap_avframe(placeboGpu(), &q.frame);
            fg_stat_skipped++;
        }
        fg_queue.clear();
        fg_next_slot_us = 0;
        fg_last_due_us = 0;
        fg_hold_until_us = 0;
        fg_drain = false;
        fg_behind = 0;
        fg_push_unshown = 1;
    }
    // (With VSync pacing the slot timeline below handles backlog itself.)
    if (fg_last_due_us > 0 && !vs_pacing)
        due = qMax(due, fg_last_due_us + interval_us * 3 / 4);
    if (!vs_pacing && due > now_us + fg_buffer_us + interval_us) {
        // Fell too far behind (burst after a long stall): drop what is queued
        // and restart the timeline instead of piling up latency.
        for (auto &q : fg_queue) {
            pl_unmap_avframe(placeboGpu(), &q.frame);
            fg_stat_skipped++;
        }
        fg_queue.clear();
        due = now_us + fg_buffer_us;
    }
    while (fg_queue.size() >= 3) {
        pl_unmap_avframe(placeboGpu(), &fg_queue.front().frame);
        fg_queue.pop_front();
        fg_stat_skipped++;
    }
    // VSync pacing (macOS, Windows): give the mid frame its own vblank and submit it
    // fg_lead_us before it (time for interpolation + render on the GPU); the
    // real frame takes the next vblank. Consecutive frames get consecutive
    // vblanks, so arrival jitter no longer decides which refresh shows an image.
    qint64 slot_us = 0;
    bool gap = false;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    if (vs_pacing) {
        auto snap_up = [&](qint64 t) { // first vblank at or after t
            const qint64 d = t - vb;
            const qint64 k = d >= 0 ? (d + per - 1) / per : -((-d) / per);
            return vb + k * per;
        };
        auto snap_near = [&](qint64 t) {
            const qint64 d = t - vb;
            const qint64 k = d >= 0 ? (d + per / 2) / per : -((-d + per / 2) / per);
            return vb + k * per;
        };
        // One image per 60 fps slot: every refresh at 60 Hz, every second one
        // at 120 Hz. The finer 120 Hz grid lets an image start up to 8 ms
        // sooner and a missed refresh costs 8 ms instead of 17.
        const qint64 img_us = static_cast<qint64>(qBound(4.0, fg_interval_ms / (fg_mid_count + 1), 30.0) * 1000.0);
        const qint64 step = per * qMax<qint64>(1, (img_us + per / 2) / per);
        const qint64 ideal = snap_up(now_us + fg_buffer_us + fg_lead_us);
        qint64 v = ideal;
        if (fg_next_slot_us > 0 && fg_next_slot_us > now_us - 100000) {
            const qint64 next = snap_near(fg_next_slot_us);
            // Thresholds in stream frames: 2x has two images per frame (step = half), 4x four.
            const qint64 frame_step = (fg_mid_count + 1) * step;
            if (next - ideal > frame_step + fg_slip_slack_us) {
                // A burst after a stream stall pushed the slot timeline ahead
                // of real time. Left alone it never comes back: every frame
                // takes the next slot, the queue limit drops frames before they
                // are due and the picture freezes. Drop what is queued and
                // restart the timeline now.
                qCInfo(chiakiGui).noquote() << QStringLiteral("[framegen] resync: slots were %1 ms ahead, dropped %2 queued")
                    .arg((next - ideal) / 1000.0, 0, 'f', 1).arg(fg_queue.size());
                for (auto &q : fg_queue) {
                    pl_unmap_avframe(placeboGpu(), &q.frame);
                    fg_stat_skipped++;
                }
                fg_queue.clear();
                fg_drain = false;
                fg_behind = 0;
            } else if (ideal <= next) {
                v = next;
                // Later than needed: a stream hiccup or burst left extra latency.
                fg_behind = next - ideal >= frame_step / 2 + fg_slip_slack_us ? fg_behind + 1 : 0;
            } else {
                gap = ideal > next; // the frame came too late for its slot
                fg_behind = 0;
            }
        } else {
            fg_behind = 0;
        }
        if (fg_behind >= 3) {
            fg_drain = true; // show the next real frame in its mid slot
            fg_behind = 0;
        }
        slot_us = v;
        due = v - fg_lead_us;
        fg_vsync_period_us = step;
        fg_vblank_us = per;
        fg_next_slot_us = v + (fg_mid_count + 1) * step;
    }
#endif
    fg_queue.push_back({frame, due, in_us, slot_us, gap});
    fg_last_due_us = due;
}

bool QmlMainWindow::fgProcessDue(qint64 now_us)
{
    // With VSync (FIFO) every present holds the screen for a full refresh, so
    // two images in one render would hide the first: advance one image per
    // render and come back right away for the next one.
    const bool one_per_render = present_vsync_enabled;
    bool advanced = false;
    constexpr qint64 slack_us = 1000; // timers fire up to ~1 ms early/late
    // One displayed image's time: half a stream frame at 2x, a quarter at 4x.
    const qint64 half_us = static_cast<qint64>(qBound(4.0, fg_interval_ms / (fg_mid_count + 1), 30.0) * 1000.0);
    // VSync pacing: the GPU work (interpolation) starts fg_lead_us before the
    // image's vblank, but the present must not go out more than one refresh
    // early or FIFO shows it on an earlier vblank. At 120 Hz the GPU needs
    // longer than a refresh, so the image is computed, then held and
    // presented present_lead_us before its vblank.
    // Above ~170 Hz one refresh minus 2 ms leaves too little time for the final
    // render (2.2 ms at 240 Hz) and images miss their vblank. There every image
    // goes out k refreshes early instead: FIFO shows each one refresh earlier
    // than its slot, the same for all, so the spacing stays even.
    qint64 present_lead_us = fg_lead_us;
    if (fg_vblank_us > 0) {
        const qint64 k = fg_vblank_us < 6000 ? (6000 + fg_vblank_us - 1) / fg_vblank_us : 1;
        present_lead_us = qMin<qint64>(fg_lead_us, k * fg_vblank_us - 2000);
    }
    // How late after its due time a wake-up got here (timer + GUI thread + render thread).
    if (fg_tick_scheduled_us > 0 && now_us >= fg_tick_scheduled_us && fg_tick_measured_us != fg_tick_scheduled_us) {
        fg_tick_measured_us = fg_tick_scheduled_us;
        fg_last_tick_late_us = now_us - fg_tick_scheduled_us;
        if (fg_tick_late_us.size() < 4096)
            fg_tick_late_us.push_back(static_cast<float>(fg_last_tick_late_us) / 1000.0f);
    }
    for (;;) {
        if (fg_hold_until_us > 0) {
            if (now_us + slack_us < fg_hold_until_us)
                break;
            fg_hold_until_us = 0;
            meas_new_image = true;
            if (fg_hold_in_us > 0) {
                meas_new_in_us = fg_hold_in_us;
                fg_hold_in_us = 0;
            }
            if (fg_showing_mid)
                fg_mid_shown_us = now_us;
            advanced = true;
            if (one_per_render)
                break;
            continue;
        }
        if (fg_mids_left > 0) {
            // 4x: the next generated frame of this pair
            if (now_us + slack_us < fg_next_mid_due_us)
                break;
            fg_mids_left--;
            fg_mid_index++;
            fg_showing_mid = true;
            meas_new_image = true;
            // Lag and miss checks measure against this frame's own due time
            // (left at the first generated frame's, every later one looked late
            // and drained the queue).
            fg_shown_due_us = fg_next_mid_due_us;
            fg_stat_mid++;
            fg_win_mid++;
            fg_next_mid_due_us += fg_vsync_period_us > 0 ? fg_vsync_period_us : half_us;
            advanced = true;
            if (one_per_render)
                break;
            continue;
        }
        if (fg_has_pending_real) {
            if (now_us + slack_us < fg_real_due_us)
                break;
            pl_unmap_avframe(placeboGpu(), &fg_shown);
            fg_shown = fg_pending_real;
            fg_pending_real = {};
            fg_has_pending_real = false;
            fg_showing_mid = false;
            meas_new_in_us = fg_pending_real_in_us;
            meas_new_image = true;
            fg_shown_due_us = fg_real_due_us;
            fg_stat_real++;
            fg_win_real++;
            const double gap_ms = (now_us - fg_mid_shown_us) / 1000.0;
            fg_stat_gap_sum_ms += gap_ms;
            fg_stat_gap_max_ms = qMax(fg_stat_gap_max_ms, gap_ms);
            advanced = true;
            if (one_per_render)
                break;
            continue;
        }
        if (fg_queue.empty() || now_us + slack_us < fg_queue.front().due_us)
            break;
        if (advanced && one_per_render)
            break;
        FgQueued next = fg_queue.front();
        fg_queue.pop_front();
        fg_push_unshown = 0;
        if (now_us - next.due_us > half_us)
            fg_stat_late++;
        const struct pl_frame *a = fg_shown.num_planes > 0 ? &fg_shown : nullptr;
        // Still interpolate when draining (keeps the interpolator's history
        // in step), but show the real frame now instead of mid + real.
        const bool drain = fg_drain && a;
        const qint64 interp_begin_us = static_cast<qint64>(chiaki_time_now_monotonic_us());
        const bool interpolated = frame_interp && frame_interp->interpolate(a, &next.frame);
        fgTimePhase(fg_t_interp_ms, interp_begin_us);
        if (interpolated && !drain) {
            fg_shown_due_us = next.due_us;
            fg_pending_real = next.frame;
            fg_pending_real_in_us = next.in_us;
            fg_has_pending_real = true;
            // Generated frames take this frame's first fg_mid_count slots, the real frame the next.
            const qint64 later_lead_us = qMin<qint64>(present_lead_us, 6000);
            fg_real_due_us = next.slot_us > 0
                ? next.slot_us + fg_mid_count * fg_vsync_period_us - later_lead_us
                : qMax(next.due_us, now_us) + fg_mid_count * half_us;
            fg_mid_index = 0;
            fg_mids_left = fg_mid_count - 1;
            fg_next_mid_due_us = next.slot_us > 0
                ? next.slot_us + fg_vsync_period_us - later_lead_us
                : qMax(next.due_us, now_us) + half_us;
            meas_gap_expected = next.gap;
            fg_showing_mid = true;
            fg_mid_shown_us = now_us;
            fg_stat_mid++;
            fg_win_mid++;
            if (next.slot_us > 0 && now_us + slack_us < next.slot_us - present_lead_us) {
                pl_gpu_flush(placeboGpu()); // start the interpolation now
                fg_hold_until_us = next.slot_us - present_lead_us;
                break;
            }
            meas_new_image = true;
        } else {
            // No mid frame (first frame / failure / backlog drain): show the
            // real frame now.
            if (next.slot_us > 0) {
                // Only the real frame takes this frame's two slots' first one;
                // pull what follows one vblank earlier (no repeated slot).
                const qint64 pull_us = fg_mid_count * fg_vsync_period_us;
                fg_next_slot_us = next.slot_us + fg_vsync_period_us;
                for (auto &q : fg_queue) {
                    if (q.slot_us > 0) {
                        q.slot_us -= pull_us;
                        q.due_us -= pull_us;
                        fg_next_slot_us = q.slot_us + (fg_mid_count + 1) * fg_vsync_period_us;
                    }
                }
                meas_gap_expected = next.gap;
            }
            if (drain) {
                fg_drain = false;
                fg_stat_drained++;
            } else if (a) {
                fg_stat_nomid++;
            }
            fg_shown_due_us = next.due_us;
            pl_unmap_avframe(placeboGpu(), &fg_shown);
            fg_shown = next.frame;
            fg_showing_mid = false;
            fg_stat_real++;
            fg_win_real++;
            if (next.slot_us > 0 && now_us + slack_us < next.slot_us - present_lead_us) {
                fg_hold_until_us = next.slot_us - present_lead_us;
                fg_hold_in_us = next.in_us;
                break;
            }
            meas_new_in_us = next.in_us;
            meas_new_image = true;
        }
        advanced = true;
    }
    fgUpdateOverlayStats(now_us);
    // Arm the next wake-up.
    qint64 next_due = 0;
    if (fg_hold_until_us > 0)
        next_due = fg_hold_until_us;
    else if (fg_mids_left > 0)
        next_due = fg_next_mid_due_us;
    else if (fg_has_pending_real)
        next_due = fg_real_due_us;
    else if (!fg_queue.empty())
        next_due = fg_queue.front().due_us;
    // (A due frame held back by one_per_render needs a fresh wake-up even if
    // its tick was armed before.)
    if (next_due > 0 && (next_due != fg_tick_scheduled_us || next_due <= now_us + slack_us)) {
        fg_tick_scheduled_us = next_due;
        scheduleFrameGenTick(next_due);
    }
    return advanced;
}

void QmlMainWindow::fgTimePhase(std::vector<float> &v, qint64 begin_us)
{
    // Frame gen only, render thread only: how long each step of a present took.
    if (!frame_interp || v.size() >= 4096)
        return;
    v.push_back(static_cast<float>(static_cast<qint64>(chiaki_time_now_monotonic_us()) - begin_us) / 1000.0f);
}

static double measPercentile(std::vector<float> &v, double q)
{
    if (v.empty())
        return 0.0;
    const size_t k = qMin(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5));
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
}

void QmlMainWindow::measPresented(qint64 present_us, bool deferred)
{
    if (!bypass_frame_queue || stream_session_active.loadAcquire() == 0)
        return;
    meas_presents++;
    if (meas_new_in_us > 0 && present_us >= meas_new_in_us && meas_lat_ms.size() < 4096) {
        meas_lat_ms.push_back((present_us - meas_new_in_us) / 1000.0f);
        if (deferred)
            meas_deferred++;
    }
    meas_new_in_us = 0;
    if (meas_new_image && frame_interp && present_vsync_enabled && fg_shown_due_us > 0 && present_us > fg_shown_due_us) {
        // Normal lag (render + GPU + wait for vblank) is under a refresh; a
        // full FIFO adds one more. Drain one slot when it stays above ~1.1.
        const double slot_us = (stream_configured_frame_interval_ms > 0.0 ? stream_configured_frame_interval_ms : 33.333) * 1000.0 / (fg_mid_count + 1);
        const double lag_us = qMin<double>(present_us - fg_shown_due_us, 100000.0);
        fg_lag_ema_us = fg_lag_ema_us * 0.9 + lag_us * 0.1;
        if (!fg_drain && fg_lag_ema_us > slot_us * 1.1) {
            fg_drain = true;
            fg_lag_ema_us -= slot_us;
        }
    }
    if (meas_new_image) {
        meas_new_image = false;
        if (meas_last_image_us > 0 && present_us > meas_last_image_us && meas_gap_ms.size() < 4096)
            meas_gap_ms.push_back((present_us - meas_last_image_us) / 1000.0f);
        // VSync pacing: an image that missed its vblank although it was
        // scheduled right after the previous one means the lead was too short
        // for the GPU; add 1 ms (max 26 ms). Every 3 s without a miss: -0.25 ms,
        // down to the measured GPU time + 1 ms (the lead can't be shorter).
        if (frame_interp && fg_vsync_period_us > 0 && meas_last_image_us > 0 && present_us > meas_last_image_us) {
            const qint64 gap_us = present_us - meas_last_image_us;
            const qint64 floor_us = qMax<qint64>(5000, fg_lead_floor_us);
            // Half a refresh is the miss threshold, but at least 6 ms: at 240 Hz
            // (2 ms) the swap call's own jitter on Windows (0.5-8 ms) looked like
            // misses and pushed the lead, and so the latency, to its 26 ms cap.
            // A real miss there costs one 4 ms refresh.
#ifdef Q_OS_WIN
            // At 4x an image lasts two 240 Hz refreshes (8.3 ms): one refresh late
            // (4.2 ms) is a visible slip, so the margin is 40% of the image step
            // there, still 6 ms at 2x.
            const qint64 miss_margin_us = qMax<qint64>(fg_vblank_us / 2, qMin<qint64>(6000, fg_vsync_period_us * 2 / 5));
#else
            const qint64 miss_margin_us = fg_vblank_us / 2; // macOS: unchanged
#endif
#ifdef Q_OS_WIN
            // Misses during an input hole are the stream's, not the GPU's: no lead raise.
            const bool in_hole = present_us < fg_hole_until_us;
#else
            const bool in_hole = false;
#endif
            if (gap_us > fg_vsync_period_us + miss_margin_us && gap_us < 250000 && !meas_gap_expected && !in_hole) {
                if (fg_lead_us < 26000) {
                    fg_lead_us = qMin<qint64>(26000, fg_lead_us + 1000);
                    fg_stat_lead_raises++;
                }
                fg_lead_clean_since_us = present_us;
            } else if (present_us - fg_lead_clean_since_us > 3000000) {
#ifdef Q_OS_WIN
                // A burst of misses (window in the background, alt-tab) leaves the
                // lead at its cap; 0.25 ms per 3 s took over a minute to come back.
                // Far above the floor, step down a quarter of the distance instead.
                fg_lead_us = qMax<qint64>(floor_us, fg_lead_us - qMax<qint64>(250, (fg_lead_us - floor_us) / 4));
#else
                fg_lead_us = qMax<qint64>(floor_us, fg_lead_us - 250);
#endif
                fg_lead_clean_since_us = present_us;
            }
            if (fg_lead_us < floor_us)
                fg_lead_us = floor_us;
        }
        meas_gap_expected = false;
        meas_last_image_us = present_us;
    }

    if (meas_last_log_us == 0)
        meas_last_log_us = present_us;
    if (present_us - meas_last_log_us < 10 * 1000000LL)
        return;
    meas_last_log_us = present_us;

    auto avg = [](const std::vector<float> &v) {
        double sum = 0.0;
        for (float x : v)
            sum += x;
        return v.empty() ? 0.0 : sum / v.size();
    };
    const double lat_avg = avg(meas_lat_ms);
    const double lat_max = meas_lat_ms.empty() ? 0.0 : *std::max_element(meas_lat_ms.begin(), meas_lat_ms.end());
    const double lat_p50 = measPercentile(meas_lat_ms, 0.50);
    const double lat_p99 = measPercentile(meas_lat_ms, 0.99);
    const double gap_max = meas_gap_ms.empty() ? 0.0 : *std::max_element(meas_gap_ms.begin(), meas_gap_ms.end());
    const double gap_p50 = measPercentile(meas_gap_ms, 0.50);
    const double gap_p99 = measPercentile(meas_gap_ms, 0.99);
    // A hitch: a new image arrived >= 1.5x later than the expected spacing
    // (a missed 60 fps slot with FG on, a missed 30 fps frame with FG off).
    // A stall: no new image for >= 250 ms (stream stopped / recovering).
    const double stream_ms = stream_configured_frame_interval_ms > 0.0 ? stream_configured_frame_interval_ms : 33.333;
    const double expected_ms = frame_interp ? stream_ms / (fg_mid_count + 1) : stream_ms;
    // lost: display slots that showed no new image (a 50 ms gap at 60 fps
    // = 2 lost), stalls left out so they do not swamp the count.
    int hitches = 0, stalls = 0, lost = 0;
    for (float g : meas_gap_ms) {
        hitches += g >= expected_ms * 1.5 ? 1 : 0;
        stalls += g >= 250.0f ? 1 : 0;
        if (g >= expected_ms * 1.5 && g < 250.0f)
            lost += static_cast<int>(std::lround(g / expected_ms)) - 1;
    }

    QString msg;
    {
        QDebug line(&msg);
        line.nospace() << "[fgmeasure] fg=" << (frame_interp ? "on" : "off")
             << " lat_n=" << meas_lat_ms.size()
             << " lat_avg_ms=" << lat_avg << " lat_p50_ms=" << lat_p50
             << " lat_p99_ms=" << lat_p99 << " lat_max_ms=" << lat_max
             << " img_n=" << meas_gap_ms.size()
             << " img_gap_p50_ms=" << gap_p50 << " img_gap_p99_ms=" << gap_p99
             << " img_gap_max_ms=" << gap_max << " hitches=" << hitches << " stalls=" << stalls
             << " lost=" << lost << " slot_ms=" << expected_ms
             << " presents=" << meas_presents << " presents_skipped=" << fg_presents_skipped
             << " renderer=" << (render_backend == RenderBackend::Vulkan ? "vulkan" : "opengl")
             << " gpu=\"" << (render_backend == RenderBackend::Vulkan ? vk_device_props.deviceName : "") << "\"";
        if (!renderer_fallback_log_reason.isEmpty())
            line << " vk_fallback=\"" << renderer_fallback_log_reason.toUtf8().constData() << "\"";
        if (meas_deferred)
            line << " deferred_present=" << meas_deferred;
        if (frame_interp) {
            const FrameInterpolator::GpuStats g = frame_interp->takeGpuStats();
            if (g.of.n > 0 && g.total_avg > 0.0)
                fg_lead_floor_us = qBound(qint64(5000), static_cast<qint64>((g.total_avg + 1.0) * 1000.0), qint64(20000));
            // Too heavy for this GPU: generating a frame takes most of a display slot and
            // frames are being dropped. Two such 10 s windows in a row step quality down
            // one level (high -> balanced -> fast); the switch happens in render().
            if (fg_skip_next_window) {
                fg_skip_next_window = false;
                fg_slow_windows = 0;
            } else if (g.of.n > 0 && frame_interp->qualityLevel() < 2) {
                // GPU work runs once per stream frame (all generated frames before
                // the first one is shown): budget 80% of half a stream frame, at 2x
                // the same as 80% of a display slot.
                const bool gpu_bound = g.total_avg > stream_ms * 0.4;
                const bool dropping = !meas_gap_ms.empty() && lost * 100 > static_cast<int>(meas_gap_ms.size()) * 5;
                fg_slow_windows = (gpu_bound && dropping) ? fg_slow_windows + 1 : 0;
                if (fg_slow_windows >= 2 && fg_quality_pending < 0) {
                    fg_quality_pending = frame_interp->qualityLevel() + 1;
                    fg_slow_windows = 0;
                }
            }
            line << " gpu_avg_ms=" << g.total_avg << " gpu_p99_ub_ms=" << g.total_p99_ub
                 << " of_n=" << g.of.n << " of_avg=" << g.of.avg << " of_p99=" << g.of.p99 << " of_max=" << g.of.max
                 << " luma_avg=" << g.luma.avg << " luma_p99=" << g.luma.p99
                 << " motion_avg=" << g.motion.avg << " motion_p99=" << g.motion.p99
                 << " mid_n=" << g.mid.n << " mid_avg=" << g.mid.avg << " mid_p99=" << g.mid.p99
                 << " mid_max=" << g.mid.max;
            const FrameInterpolator::QualityStats q = frame_interp->takeQualityStats();
            if (q.n)
                line << " q_n=" << q.n << " q_bad=" << q.bad_avg << " q_hold=" << q.hold_avg
                     << " q_poor=" << q.poor_frames << " q_motion=" << q.motion_avg
                     << " q_motion_p99=" << q.motion_p99 << " q_motion_max=" << q.motion_max
                     << " q_fast_n=" << q.fast_n << " q_fast_bad=" << q.fast_bad_avg
                     << " q_fast_hold=" << q.fast_hold_avg;
        }
    }
    qCInfo(chiakiGui).noquote() << msg;
    meas_lat_ms.clear();
    meas_gap_ms.clear();
    meas_deferred = 0;
    meas_presents = 0;
    fg_presents_skipped = 0;
}

void QmlMainWindow::fgLogStats(qint64 now_us)
{
    if (now_us - fg_last_log_us <= 10 * 1000000LL)
        return;
    const double secs = fg_last_log_us > 0 ? (now_us - fg_last_log_us) / 1e6 : 0.0;
    fg_last_log_us = now_us;
    qCInfo(chiakiGui).nospace() << "[framegen] produced=" << frame_interp->producedFrames()
        << " failed=" << frame_interp->failedFrames()
        << " interval_ms=" << fg_interval_ms
        << " buffer_ms=" << fg_buffer_us / 1000.0
        << " vsync_pacing=" << (fg_vsync_period_us > 0 ? 1 : 0) << " vblank_ms=" << fg_vblank_us / 1000.0 << " lead_ms=" << fg_lead_us / 1000.0 << " lead_floor_ms=" << fg_lead_floor_us / 1000.0
        << " lead_raises=" << fg_stat_lead_raises
        << " mid_fps=" << (secs > 0 ? fg_stat_mid / secs : 0.0)
        << " real_fps=" << (secs > 0 ? fg_stat_real / secs : 0.0)
        << " skipped=" << fg_stat_skipped
        << " late=" << fg_stat_late
        << " nomid=" << fg_stat_nomid
        << " stream_lost=" << fg_stat_stream_lost
        << " drained=" << fg_stat_drained << " catch_up=" << fg_stat_catch_up << " lag_ms=" << fg_lag_ema_us / 1000.0
        << " mid_to_real_avg_ms=" << (fg_stat_real ? fg_stat_gap_sum_ms / fg_stat_real : 0.0)
        << " mid_to_real_max_ms=" << fg_stat_gap_max_ms
        << " acquire_p50_ms=" << measPercentile(fg_t_acquire_ms, 0.5) << " acquire_p99_ms=" << measPercentile(fg_t_acquire_ms, 0.99)
        << " render_p50_ms=" << measPercentile(fg_t_render_ms, 0.5) << " render_p99_ms=" << measPercentile(fg_t_render_ms, 0.99)
        << " submit_p99_ms=" << measPercentile(fg_t_submit_ms, 0.99)
        << " swap_p50_ms=" << measPercentile(fg_t_swap_ms, 0.5) << " swap_p99_ms=" << measPercentile(fg_t_swap_ms, 0.99)
        << " interp_p99_ms=" << measPercentile(fg_t_interp_ms, 0.99)
        << " cycle_n=" << fg_t_cycle_ms.size() << " cycle_p50_ms=" << measPercentile(fg_t_cycle_ms, 0.5)
        << " cycle_p99_ms=" << measPercentile(fg_t_cycle_ms, 0.99)
        << " cycle_max_ms=" << (fg_t_cycle_ms.empty() ? 0.0f : *std::max_element(fg_t_cycle_ms.begin(), fg_t_cycle_ms.end()))
        << " tick_late_n=" << fg_tick_late_us.size()
        << " tick_late_p50_ms=" << measPercentile(fg_tick_late_us, 0.5)
        << " tick_late_p99_ms=" << measPercentile(fg_tick_late_us, 0.99)
        << " tick_late_max_ms=" << (fg_tick_late_us.empty() ? 0.0f : *std::max_element(fg_tick_late_us.begin(), fg_tick_late_us.end()))
        << " src_slips=" << fg_stat_src_slips
        << " src_delay_max_ms=" << (fg_src_lat_n > 0 ? *std::max_element(fg_src_lat_us.begin(), fg_src_lat_us.begin() + qMin<int>(fg_src_lat_n, static_cast<int>(fg_src_lat_us.size()))) / 1000.0 : 0.0);
    fg_tick_late_us.clear();
    fg_t_acquire_ms.clear();
    fg_t_render_ms.clear();
    fg_t_submit_ms.clear();
    fg_t_swap_ms.clear();
    fg_t_interp_ms.clear();
    fg_t_cycle_ms.clear();
    fg_stat_mid = fg_stat_real = fg_stat_skipped = fg_stat_late = fg_stat_nomid = fg_stat_stream_lost = fg_stat_drained = 0;
    fg_stat_src_slips = 0;
    fg_stat_catch_up = 0;
    fg_stat_lead_raises = 0;
    fg_stat_gap_sum_ms = fg_stat_gap_max_ms = 0.0;
}
