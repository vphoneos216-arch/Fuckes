// Aim Silent — a single hardware WRITE watchpoint that overrides the
// shot direction the game itself stores.
//
// This is hook.h's Aim Silent mechanism, which is a different thing from
// the execute breakpoints aim_hwbp_* installs: those trap a code address
// and rewrite float registers inside the raycast. This one watches the
// DATA address the direction vector lives at, and when the game writes
// its own direction there, the trap replaces the three general-purpose
// registers carrying the value with ours. The game's write still happens
// -- it just lands with our numbers, so there is no out-of-band memory
// write anywhere.
//
// Conventions are taken verbatim from hook.h's verified helpers
// (AimHookState::PdHwbpArmSilentDir and TwtHwbpArmSilentDir):
//   * write-type watchpoint on aimInfo+raycast, all threads
//   * x0 = bits(dir.X), x1 = bits(dir.Y), x2 = bits(dir.Z)
//   * dir is the raw target-minus-origin delta, NOT normalized
// Type 2 is the write type in every backend here (PARADISE_BP_WRITE,
// DitPro HWBP_TYPE_W, and the Linux hw_breakpoint value TwT and NB9
// both use), which is also why exec is 4 everywhere.
//
// Deliberately NO fallback: if the watchpoint cannot be armed, this
// reports failure and writes nothing. A direct store to the direction
// field is exactly the visible out-of-band write the breakpoint exists
// to avoid, so it is not here as a safety net.

    static inline uint64_t silent_float_bits(float value) {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return static_cast<uint64_t>(bits);
    }

    bool silent_bp_supported() {
        return selected_driver_ == 3 || selected_driver_ == 4 ||
               selected_driver_ == 6 || selected_driver_ == 7;
    }
    const char* silent_bp_stage() const { return silent_bp_stage_; }
    int silent_bp_error() const { return silent_bp_error_; }
    bool silent_bp_armed() const { return silent_bp_addr_ != 0; }

    bool silent_bp_fail(const char* stage, int error) {
        silent_bp_stage_ = stage;
        silent_bp_error_ = error;
        return false;
    }

    // Installs the watchpoint if needed, then pushes the current direction
    // into it. Safe to call every poll: the install only re-runs when the
    // watched address changes.
    bool silent_bp_arm(uintptr_t address, const float dir[3]) {
        if (!address || !dir) return silent_bp_fail("Aim Silent arguments", EINVAL);
        if (!silent_bp_supported()) return silent_bp_fail("Aim Silent driver support", ENOTSUP);
        if (pid <= 0) return silent_bp_fail("Aim Silent target process", ESRCH);

        const uint64_t values[3] = {
            silent_float_bits(dir[0]), silent_float_bits(dir[1]), silent_float_bits(dir[2])
        };

        std::lock_guard<std::mutex> lock(paradise_lock);

        if (selected_driver_ == 3) {
            // Paradise shares ONE point set between every feature: hwbp_set
            // replaces it wholesale. Arming here while the aim engine holds
            // points would silently wipe Aimbot/Silent Collider, so refuse
            // instead of breaking them behind the user's back.
            if (bp_hardware_active && silent_bp_addr_ == 0)
                return silent_bp_fail("Aim Silent needs the Paradise point set, which the aim engine is using", EBUSY);
            if (silent_bp_addr_ != address) {
                paradise_bp_point_config point{};
                point.address = address;
                point.type    = PARADISE_BP_WRITE;
                point.length  = 12;              // Vector3 = 3 floats
                point.scope   = PARADISE_BP_ALL_THREADS;
                point.reserved = 0;
                if (!paradise_bp_ready() || !paradise->hwbp_set(&point, 1))
                    return silent_bp_fail("Aim Silent Paradise watchpoint installation", errno);
                silent_bp_addr_ = address;
            }
            paradise_bp_record record{};
            record.x0 = values[0];
            record.x1 = values[1];
            record.x2 = values[2];
            if (!paradise->hwbp_set_record(0, 0, &record))
                return silent_bp_fail("Aim Silent Paradise register override", errno);
            silent_bp_stage_ = "Aim Silent armed (Paradise write watchpoint)";
            silent_bp_error_ = 0;
            return true;
        }

        if (selected_driver_ == 4) {
            if (twt_fd < 0) return silent_bp_fail("Aim Silent TWT device", ENODEV);
            if (silent_bp_addr_ != address) {
                silent_bp_release_locked();
                if (ioctl(twt_fd, twt_bp::check, 0) != 0 && ioctl(twt_fd, twt_bp::init, 0) != 0)
                    return silent_bp_fail("Aim Silent TWT initialization", errno);
                // Watchpoints are per-thread on TWT, and the thread that
                // stores the direction is not known ahead of time, so every
                // live thread gets one. ENOSPC on some threads is tolerated
                // as long as at least one armed.
                const auto tids = native_thread_ids();
                if (tids.empty()) return silent_bp_fail("Aim Silent TWT thread enumeration", ESRCH);
                for (pid_t tid : tids) {
                    twt_bp::Install request{};
                    request.pid     = tid;
                    request.address = address;
                    request.length  = 4;
                    request.type    = 2;          // write
                    request.flags   = 1;
                    errno = 0;
                    if (ioctl(twt_fd, twt_bp::install, &request) != 0) continue;
                    if (!request.address) continue; // handle comes back in place
                    silent_twt_handles_.push_back(request.address);
                }
                if (silent_twt_handles_.empty())
                    return silent_bp_fail("Aim Silent TWT watchpoint installation", errno ? errno : ENOSPC);
                silent_bp_addr_ = address;
            }
            alignas(16) twt_bp::Registers registers{};
            registers.x[0] = values[0];
            registers.x[1] = values[1];
            registers.x[2] = values[2];
            const uint64_t gp_mask = (1ULL << 0) | (1ULL << 1) | (1ULL << 2);
            bool any = false;
            for (uint64_t handle : silent_twt_handles_) {
                twt_bp::Modify request{handle, gp_mask, 0, reinterpret_cast<uint64_t>(&registers)};
                errno = 0;
                if (ioctl(twt_fd, twt_bp::modify, &request) == 0) any = true;
            }
            if (!any) return silent_bp_fail("Aim Silent TWT register override", errno);
            silent_bp_stage_ = "Aim Silent armed (TWT write watchpoint)";
            silent_bp_error_ = 0;
            return true;
        }

        if (selected_driver_ == 6) {
            if (!nb9_connected || !nb9_driver) return silent_bp_fail("Aim Silent NB9 driver", ENODEV);
            nb9::HW_BP_INFO info{};
            info.pid  = pid;
            info.addr = address;
            info.type = 2;   // write
            info.len  = 4;
            info.is_write_gp_regs = true;
            info.gp_reg_count     = 3;
            for (int i = 0; i < 3; ++i) {
                info.gp_reg_indices[i] = i;
                info.gp_reg_values[i]  = values[i];
            }
            const bool fresh_point = (silent_bp_addr_ != address);
            if (fresh_point) silent_bp_release_locked();
            errno = 0;
            const bool ok = fresh_point ? nb9_driver->AddHwBp(&info)
                                        : nb9_driver->UpdateAndEnableHwBp(&info);
            if (!ok) return silent_bp_fail(fresh_point ? "Aim Silent NB9 watchpoint installation"
                                                      : "Aim Silent NB9 register override", errno);
            silent_bp_addr_ = address;
            silent_bp_stage_ = "Aim Silent armed (NB9 write watchpoint)";
            silent_bp_error_ = 0;
            return true;
        }

        // DitPro: per-TID, same shape as its execute points.
        if (!ditpro_connected || !ditpro_driver) return silent_bp_fail("Aim Silent DitPro driver", ENODEV);
        if (silent_bp_addr_ != address) {
            silent_bp_release_locked();
            const auto tids = ditpro::Driver::all_tids(pid);
            if (tids.empty()) return silent_bp_fail("Aim Silent DitPro thread enumeration", ESRCH);
            errno = 0;
            for (int tid : tids)
                if (ditpro_driver->bp_install_typed(tid, address, ditpro::kTypeWrite, 4))
                    silent_ditpro_tids_.push_back(tid);
            if (silent_ditpro_tids_.empty())
                return silent_bp_fail("Aim Silent DitPro watchpoint installation", errno);
            silent_bp_addr_ = address;
        }
        const uint32_t reg_mask = (1u << 0) | (1u << 1) | (1u << 2);
        bool any = false;
        for (int tid : silent_ditpro_tids_)
            if (ditpro_driver->bp_override_gp(tid, address, reg_mask, values, 3)) any = true;
        if (!any) return silent_bp_fail("Aim Silent DitPro register override", errno);
        silent_bp_stage_ = "Aim Silent armed (DitPro write watchpoint)";
        silent_bp_error_ = 0;
        return true;
    }

    // Withdraws the override and uninstalls the watchpoint. Called when the
    // feature is switched off, the target is lost, or the watched address
    // moved; never leaves an edit behind on a thread.
    bool silent_bp_release_locked() {
        bool ok = true;
        if (selected_driver_ == 3) {
            if (silent_bp_addr_ && paradise_bp_ready()) ok = paradise->hwbp_remove();
        } else if (selected_driver_ == 4) {
            if (twt_fd >= 0) {
                for (uint64_t handle : silent_twt_handles_) {
                    alignas(16) twt_bp::Registers registers{};
                    twt_bp::Modify clear{handle, 0, 0, reinterpret_cast<uint64_t>(&registers)};
                    ioctl(twt_fd, twt_bp::modify, &clear);
                    // twt_bp::remove takes a pointer to the handle itself,
                    // not a struct -- same as the existing cleanup paths.
                    uint64_t victim = handle;
                    errno = 0;
                    if (ioctl(twt_fd, twt_bp::remove, &victim) != 0 && errno != ENOENT) ok = false;
                }
            }
            silent_twt_handles_.clear();
        } else if (selected_driver_ == 6) {
            if (silent_bp_addr_ && nb9_connected && nb9_driver)
                ok = nb9_driver->DisableHwBp(pid, silent_bp_addr_);
        } else if (selected_driver_ == 7) {
            if (ditpro_connected && ditpro_driver && silent_bp_addr_) {
                for (int tid : silent_ditpro_tids_) {
                    ditpro_driver->bp_override_gp(tid, silent_bp_addr_, 0, nullptr, 0);
                    if (!ditpro_driver->bp_remove(tid, silent_bp_addr_)) ok = false;
                }
            }
            silent_ditpro_tids_.clear();
        }
        silent_bp_addr_ = 0;
        return ok;
    }

    bool silent_bp_disarm() {
        std::lock_guard<std::mutex> lock(paradise_lock);
        if (!silent_bp_addr_ && silent_twt_handles_.empty() && silent_ditpro_tids_.empty()) {
            silent_bp_stage_ = "Aim Silent off";
            return true;
        }
        const bool ok = silent_bp_release_locked();
        silent_bp_stage_ = ok ? "Aim Silent off" : "Aim Silent disarm incomplete";
        return ok;
    }
