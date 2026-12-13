/*
 * Application: ORBIT CAD
 * Version:     1.0
 * Date:        2026-12-13
 * Author:      Karol Przespolewski
 */

#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define APP_NAME "ORBIT CAD KENSINGTON"
#define APP_VERSION "1.0"
#define APP_DATE "2026-12-13"
#define APP_AUTHOR "Karol Przespolewski"

#define RETURN_STEP_MAX 16
#define CORNER_CLAMP_MAX -10000
#define REOPEN_DELAY_MS 500
#define DEFAULT_DEVICE "/dev/input/by-id/usb-047d_Kensington_Eagle_Trackball_Mouse-event-mouse"

typedef struct {
    char device[512];
    int idle_release_ms;
    int slow_window_ms;
    int return_cursor;
    int return_to_center;
    int center_x;
    int center_y;
    int move_threshold;
    int cad_mode;
    int combo_window_ms;
} config_t;

static volatile sig_atomic_t running = 1;
static volatile sig_atomic_t reload_cfg = 0;

static void handle_sig(int sig) {
    if (sig == SIGHUP) {
        reload_cfg = 1;
    } else {
        running = 0;
    }
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000LL);
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static int ensure_dir(const char *path, mode_t mode) {
    if (mkdir(path, mode) == 0) {
        return 0;
    }
    if (errno == EEXIST) {
        return 0;
    }
    return -1;
}

static int ensure_dirs(void) {
    const char *home = getenv("HOME");
    if (!home || !*home) return -1;

    char p1[512], p2[512], p3[512], p4[512], p5[512];
    snprintf(p1, sizeof(p1), "%s/.local", home);
    snprintf(p2, sizeof(p2), "%s/.local/bin", home);
    snprintf(p3, sizeof(p3), "%s/.config", home);
    snprintf(p4, sizeof(p4), "%s/.config/systemd", home);
    snprintf(p5, sizeof(p5), "%s/.config/systemd/user", home);

    if (ensure_dir(p1, 0755) != 0) return -1;
    if (ensure_dir(p2, 0755) != 0) return -1;
    if (ensure_dir(p3, 0755) != 0) return -1;
    if (ensure_dir(p4, 0755) != 0) return -1;
    if (ensure_dir(p5, 0755) != 0) return -1;
    return 0;
}

static void set_default_config(config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->device, sizeof(cfg->device), "%s", DEFAULT_DEVICE);
    cfg->idle_release_ms = 250;
    cfg->slow_window_ms = 700;
    cfg->return_cursor = 0;
    cfg->return_to_center = 1;
    cfg->center_x = 960;
    cfg->center_y = 540;
    cfg->move_threshold = 1;
    cfg->cad_mode = 1;
    cfg->combo_window_ms = 250;
}

static int write_default_config_if_missing(const char *cfg_path) {
    if (access(cfg_path, F_OK) == 0) {
        fprintf(stderr, "Config already exists: %s (skipping overwrite)\n", cfg_path);
        return 0;
    }

    FILE *f = fopen(cfg_path, "w");
    if (!f) {
        perror("fopen config");
        return -1;
    }

    fprintf(f,
            "device = %s\n"
            "idle_release_ms = 250\n"
            "slow_window_ms = 700\n"
            "return_cursor = 0\n"
            "return_to_center = 1\n"
            "center_x = 960\n"
            "center_y = 540\n"
            "move_threshold = 1\n"
            "cad_mode = 1\n"
            "combo_window_ms = 250\n",
            DEFAULT_DEVICE);

    fclose(f);
    fprintf(stderr, "Created default config: %s\n", cfg_path);
    return 0;
}

static int copy_file(const char *src_path, const char *dst_path, mode_t mode) {
    int in_fd = open(src_path, O_RDONLY);
    if (in_fd < 0) {
        perror("open source binary");
        return -1;
    }

    char tmp_path[600];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", dst_path, (int)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        close(in_fd);
        return -1;
    }

    int out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out_fd < 0) {
        perror("open target binary");
        close(in_fd);
        return -1;
    }

    char buf[8192];
    ssize_t r;
    while ((r = read(in_fd, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(out_fd, buf + off, (size_t)(r - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                perror("write binary");
                close(in_fd);
                close(out_fd);
                unlink(tmp_path);
                return -1;
            }
            off += w;
        }
    }

    if (r < 0) {
        perror("read source binary");
        close(in_fd);
        close(out_fd);
        unlink(tmp_path);
        return -1;
    }

    close(in_fd);
    if (close(out_fd) != 0) {
        perror("close target binary");
        unlink(tmp_path);
        return -1;
    }

    if (chmod(tmp_path, mode) != 0) {
        perror("chmod binary");
        unlink(tmp_path);
        return -1;
    }

    if (rename(tmp_path, dst_path) != 0) {
        perror("rename binary");
        unlink(tmp_path);
        return -1;
    }

    return 0;
}

static int run_cmd(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return -1;
    }
    return 0;
}

static int install_service(void) {
    const char *home = getenv("HOME");
    if (!home || !*home) {
        fprintf(stderr, "HOME environment variable is not set\n");
        return 1;
    }

    if (ensure_dirs() != 0) {
        fprintf(stderr, "Failed to create required directories under %s\n", home);
        return 1;
    }

    char exe_path[512];
    ssize_t len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (len <= 0) {
        perror("readlink /proc/self/exe");
        return 1;
    }
    exe_path[len] = '\0';

    char bin_dst[512];
    char cfg_path[512];
    char svc_path[512];
    snprintf(bin_dst, sizeof(bin_dst), "%s/.local/bin/orbit_cad", home);
    snprintf(cfg_path, sizeof(cfg_path), "%s/.config/orbit_cad.conf", home);
    snprintf(svc_path, sizeof(svc_path), "%s/.config/systemd/user/orbit-cad.service", home);

    if (copy_file(exe_path, bin_dst, 0755) != 0) {
        return 1;
    }
    fprintf(stderr, "Installed binary: %s\n", bin_dst);

    if (write_default_config_if_missing(cfg_path) != 0) {
        return 1;
    }

    FILE *sf = fopen(svc_path, "w");
    if (!sf) {
        perror("fopen systemd unit");
        return 1;
    }

    fprintf(sf,
            "[Unit]\n"
            "Description=%s daemon v%s\n"
            "After=graphical-session.target\n"
            "\n"
            "[Service]\n"
            "Type=simple\n"
            "ExecStart=%%h/.local/bin/orbit_cad\n"
            "ExecReload=/bin/kill -HUP $MAINPID\n"
            "Restart=on-failure\n"
            "RestartSec=2s\n"
            "\n"
            "[Install]\n"
            "WantedBy=default.target\n",
            APP_NAME, APP_VERSION);
    fclose(sf);
    fprintf(stderr, "Wrote systemd unit: %s\n", svc_path);

    char *cmd_reload[] = { "systemctl", "--user", "daemon-reload", NULL };
    char *cmd_enable[] = { "systemctl", "--user", "enable", "--now", "orbit-cad.service", NULL };

    if (run_cmd(cmd_reload) != 0) {
        fprintf(stderr, "Warning: systemctl --user daemon-reload failed\n");
    }
    if (run_cmd(cmd_enable) != 0) {
        fprintf(stderr, "Error: systemctl --user enable --now orbit-cad.service failed\n");
        return 1;
    }

    fprintf(stderr, "Service orbit-cad.service installed and started.\n");
    return 0;
}

static int uninstall_service(void) {
    const char *home = getenv("HOME");
    if (!home || !*home) {
        fprintf(stderr, "HOME environment variable is not set\n");
        return 1;
    }

    char *cmd_disable[] = { "systemctl", "--user", "disable", "--now", "orbit-cad.service", NULL };
    char *cmd_reload[] = { "systemctl", "--user", "daemon-reload", NULL };

    (void)run_cmd(cmd_disable);

    char svc_path[512];
    char bin_dst[512];
    snprintf(svc_path, sizeof(svc_path), "%s/.config/systemd/user/orbit-cad.service", home);
    snprintf(bin_dst, sizeof(bin_dst), "%s/.local/bin/orbit_cad", home);

    if (unlink(svc_path) == 0) {
        fprintf(stderr, "Removed systemd unit: %s\n", svc_path);
    } else if (errno != ENOENT) {
        perror("unlink service");
    }

    if (unlink(bin_dst) == 0) {
        fprintf(stderr, "Removed binary: %s\n", bin_dst);
    } else if (errno != ENOENT) {
        perror("unlink binary");
    }

    (void)run_cmd(cmd_reload);
    fprintf(stderr, "Service orbit-cad uninstalled.\n");
    return 0;
}

static void load_config(config_t *cfg, const char *cli_device) {
    set_default_config(cfg);

    const char *home = getenv("HOME");
    if (home && *home) {
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/.config/orbit_cad.conf", home);
        if (n > 0 && (size_t)n < sizeof(path)) {
            FILE *f = fopen(path, "r");
            if (f) {
                char line[600];
                while (fgets(line, sizeof(line), f)) {
                    char *hash = strchr(line, '#');
                    if (hash) *hash = '\0';

                    char *s = trim_ws(line);
                    if (!*s) continue;

                    char *eq = strchr(s, '=');
                    if (!eq) continue;
                    *eq = '\0';

                    char *key = trim_ws(s);
                    char *val = trim_ws(eq + 1);
                    if (!*key || !*val) continue;

                    if (strcmp(key, "device") == 0) {
                        snprintf(cfg->device, sizeof(cfg->device), "%s", val);
                        continue;
                    }

                    char *endptr = NULL;
                    errno = 0;
                    long v = strtol(val, &endptr, 10);
                    if (errno != 0 || endptr == val || *trim_ws(endptr) != '\0') continue;

                    if (strcmp(key, "idle_release_ms") == 0 && v >= 10 && v <= 10000) {
                        cfg->idle_release_ms = (int)v;
                    } else if (strcmp(key, "slow_window_ms") == 0 && v >= 0 && v <= 10000) {
                        cfg->slow_window_ms = (int)v;
                    } else if (strcmp(key, "return_cursor") == 0) {
                        cfg->return_cursor = (v != 0) ? 1 : 0;
                    } else if (strcmp(key, "return_to_center") == 0) {
                        cfg->return_to_center = (v != 0) ? 1 : 0;
                    } else if (strcmp(key, "center_x") == 0 && v >= 0 && v <= 20000) {
                        cfg->center_x = (int)v;
                    } else if (strcmp(key, "center_y") == 0 && v >= 0 && v <= 20000) {
                        cfg->center_y = (int)v;
                    } else if (strcmp(key, "move_threshold") == 0 && v >= 1 && v <= 100) {
                        cfg->move_threshold = (int)v;
                    } else if (strcmp(key, "cad_mode") == 0) {
                        cfg->cad_mode = (v != 0) ? 1 : 0;
                    } else if (strcmp(key, "combo_window_ms") == 0 && v >= 20 && v <= 2000) {
                        cfg->combo_window_ms = (int)v;
                    }
                }
                fclose(f);
            }
        }
    }

    if (cli_device && *cli_device) {
        snprintf(cfg->device, sizeof(cfg->device), "%s", cli_device);
    }

    fprintf(stderr,
            "Config: dev=%s idle=%dms slow=%dms ret=%d center=%d(%d,%d) thr=%d cad=%d combo=%dms\n",
            cfg->device, cfg->idle_release_ms, cfg->slow_window_ms,
            cfg->return_cursor, cfg->return_to_center, cfg->center_x, cfg->center_y,
            cfg->move_threshold, cfg->cad_mode, cfg->combo_window_ms);
}

static void emit(struct libevdev_uinput *uidev, unsigned int type, unsigned int code, int val) {
    libevdev_uinput_write_event(uidev, type, code, val);
    libevdev_uinput_write_event(uidev, EV_SYN, SYN_REPORT, 0);
}

static void send_rel_steps(struct libevdev_uinput *uidev, int total_x, int total_y) {
    int rem_x = total_x;
    int rem_y = total_y;

    while (rem_x != 0 || rem_y != 0) {
        int step_x = 0;
        int step_y = 0;

        if (rem_x != 0) {
            if (rem_x > RETURN_STEP_MAX) step_x = RETURN_STEP_MAX;
            else if (rem_x < -RETURN_STEP_MAX) step_x = -RETURN_STEP_MAX;
            else step_x = rem_x;

            libevdev_uinput_write_event(uidev, EV_REL, REL_X, step_x);
            rem_x -= step_x;
        }

        if (rem_y != 0) {
            if (rem_y > RETURN_STEP_MAX) step_y = RETURN_STEP_MAX;
            else if (rem_y < -RETURN_STEP_MAX) step_y = -RETURN_STEP_MAX;
            else step_y = rem_y;

            libevdev_uinput_write_event(uidev, EV_REL, REL_Y, step_y);
            rem_y -= step_y;
        }

        libevdev_uinput_write_event(uidev, EV_SYN, SYN_REPORT, 0);
    }
}

static void move_cursor_to_center(struct libevdev_uinput *uidev, int center_x, int center_y) {
    send_rel_steps(uidev, CORNER_CLAMP_MAX, CORNER_CLAMP_MAX);
    send_rel_steps(uidev, center_x, center_y);
}

static void finish_cursor_action(struct libevdev_uinput *uidev, int *dx, int *dy,
                                 int return_cursor, int return_to_center,
                                 int center_x, int center_y) {
    if (return_to_center) {
        move_cursor_to_center(uidev, center_x, center_y);
    } else if (return_cursor) {
        send_rel_steps(uidev, -(*dx), -(*dy));
    }
    *dx = 0;
    *dy = 0;
}

static void end_orbit(struct libevdev_uinput *uidev, bool *orbit_held, bool *in_slow_window,
                      int *orbit_dx, int *orbit_dy, int return_cursor,
                      int return_to_center, int center_x, int center_y) {
    if (*orbit_held) {
        emit(uidev, EV_KEY, BTN_LEFT, 0);
        *orbit_held = false;
    }
    *in_slow_window = false;
    finish_cursor_action(uidev, orbit_dx, orbit_dy,
                         return_cursor, return_to_center, center_x, center_y);
}

typedef struct {
    int fd;
    struct libevdev *dev;
    bool left_down;
    bool right_down;
    bool orbit_held;
    bool in_slow_window;
    bool pan_held;
    bool esc_held;
    bool combo_consumed_left;
    bool combo_consumed_right;
    long long first_btn_ms;
    int orbit_dx;
    int orbit_dy;
    int pan_dx;
    int pan_dy;
    long long last_move_ms;
} dev_state_t;

static void reset_dev_state(struct libevdev_uinput *uidev, dev_state_t *st, const config_t *cfg) {
    end_orbit(uidev, &st->orbit_held, &st->in_slow_window, &st->orbit_dx, &st->orbit_dy,
              cfg->return_cursor, cfg->return_to_center, cfg->center_x, cfg->center_y);
    if (st->pan_held) {
        emit(uidev, EV_KEY, BTN_RIGHT, 0);
        st->pan_held = false;
        finish_cursor_action(uidev, &st->pan_dx, &st->pan_dy,
                             cfg->return_cursor, cfg->return_to_center, cfg->center_x, cfg->center_y);
    }
    if (st->esc_held) {
        emit(uidev, EV_KEY, KEY_ESC, 0);
        st->esc_held = false;
    }
    st->left_down = false;
    st->right_down = false;
    st->combo_consumed_left = false;
    st->combo_consumed_right = false;
    st->first_btn_ms = 0;
    st->last_move_ms = 0;
}

static void close_device(struct libevdev_uinput *uidev, dev_state_t *st, const config_t *cfg) {
    reset_dev_state(uidev, st, cfg);
    if (st->dev) {
        libevdev_grab(st->dev, LIBEVDEV_UNGRAB);
        libevdev_free(st->dev);
        st->dev = NULL;
    }
    if (st->fd >= 0) {
        close(st->fd);
        st->fd = -1;
    }
}

static bool try_open_device(const char *path, dev_state_t *st) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }

    struct libevdev *dev = NULL;
    if (libevdev_new_from_fd(fd, &dev) < 0) {
        close(fd);
        return false;
    }

    if (libevdev_grab(dev, LIBEVDEV_GRAB) < 0) {
        libevdev_free(dev);
        close(fd);
        return false;
    }

    st->fd = fd;
    st->dev = dev;
    return true;
}

static void toggle_cad_mode(struct libevdev_uinput *uidev, dev_state_t *st, config_t *cfg) {
    reset_dev_state(uidev, st, cfg);
    cfg->cad_mode = cfg->cad_mode ? 0 : 1;
    fprintf(stderr, "Toggled cad_mode -> %d\n", cfg->cad_mode);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--install") == 0) {
        return install_service();
    }
    if (argc >= 2 && strcmp(argv[1], "--uninstall") == 0) {
        return uninstall_service();
    }

    const char *cli_device = (argc >= 2) ? argv[1] : NULL;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    fprintf(stderr, "%s v%s (%s) by %s\n", APP_NAME, APP_VERSION, APP_DATE, APP_AUTHOR);

    config_t cfg;
    load_config(&cfg, cli_device);

    struct libevdev *virt = libevdev_new();
    libevdev_set_name(virt, "Kensington Orbit CAD");
    libevdev_enable_event_type(virt, EV_REL);
    libevdev_enable_event_code(virt, EV_REL, REL_X, NULL);
    libevdev_enable_event_code(virt, EV_REL, REL_Y, NULL);
    libevdev_enable_event_code(virt, EV_REL, REL_WHEEL, NULL);
    libevdev_enable_event_code(virt, EV_REL, REL_WHEEL_HI_RES, NULL);

    libevdev_enable_event_type(virt, EV_KEY);
    libevdev_enable_event_code(virt, EV_KEY, BTN_LEFT, NULL);
    libevdev_enable_event_code(virt, EV_KEY, BTN_RIGHT, NULL);
    libevdev_enable_event_code(virt, EV_KEY, KEY_ESC, NULL);

    struct libevdev_uinput *uidev = NULL;
    if (libevdev_uinput_create_from_device(virt, LIBEVDEV_UINPUT_OPEN_MANAGED, &uidev) < 0) {
        perror("libevdev_uinput_create_from_device");
        libevdev_free(virt);
        return 1;
    }

    dev_state_t st;
    memset(&st, 0, sizeof(st));
    st.fd = -1;

    while (running) {
        if (reload_cfg) {
            reload_cfg = 0;
            char old_dev[512];
            snprintf(old_dev, sizeof(old_dev), "%s", cfg.device);
            load_config(&cfg, cli_device);
            if (strcmp(old_dev, cfg.device) != 0) {
                close_device(uidev, &st, &cfg);
            } else if (!cfg.cad_mode) {
                reset_dev_state(uidev, &st, &cfg);
            }
        }

        if (st.fd < 0) {
            if (try_open_device(cfg.device, &st)) {
                fprintf(stderr, "Active for: %s (%s)\n", libevdev_get_name(st.dev), cfg.device);
            } else {
                struct timespec ts = { .tv_sec = 0, .tv_nsec = REOPEN_DELAY_MS * 1000000L };
                nanosleep(&ts, NULL);
                continue;
            }
        }

        int timeout = -1;
        if (cfg.cad_mode && st.orbit_held) {
            long long elapsed = now_ms() - st.last_move_ms;
            long long target = st.in_slow_window
                                   ? (long long)cfg.slow_window_ms
                                   : (long long)cfg.idle_release_ms;
            long long rem = target - elapsed;
            timeout = (rem > 0) ? (int)rem : 0;
        }

        struct pollfd pfd = { .fd = st.fd, .events = POLLIN };
        int ret = poll(&pfd, 1, timeout);

        if (ret == 0 && cfg.cad_mode && st.orbit_held) {
            long long elapsed = now_ms() - st.last_move_ms;
            if (!st.in_slow_window && elapsed >= cfg.idle_release_ms) {
                if (cfg.slow_window_ms > cfg.idle_release_ms && elapsed < cfg.slow_window_ms) {
                    st.in_slow_window = true;
                } else {
                    end_orbit(uidev, &st.orbit_held, &st.in_slow_window,
                              &st.orbit_dx, &st.orbit_dy,
                              cfg.return_cursor, cfg.return_to_center, cfg.center_x, cfg.center_y);
                }
            } else if (st.in_slow_window && elapsed >= cfg.slow_window_ms) {
                end_orbit(uidev, &st.orbit_held, &st.in_slow_window,
                          &st.orbit_dx, &st.orbit_dy,
                          cfg.return_cursor, cfg.return_to_center, cfg.center_x, cfg.center_y);
            }
            continue;
        }

        if (ret < 0) {
            if (errno == EINTR) continue;
            close_device(uidev, &st, &cfg);
            continue;
        }

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "Device lost, waiting for reconnect...\n");
            close_device(uidev, &st, &cfg);
            continue;
        }

        struct input_event ev;
        bool need_reopen = false;
        while (running) {
            int rc = libevdev_next_event(st.dev, LIBEVDEV_READ_FLAG_NORMAL, &ev);
            if (rc == LIBEVDEV_READ_STATUS_SUCCESS) {
                if (ev.type == EV_KEY && (ev.code == BTN_LEFT || ev.code == BTN_RIGHT)) {
                    bool pressed = (ev.value != 0);
                    long long t_now = now_ms();

                    if (pressed) {
                        if (!st.left_down && !st.right_down) {
                            st.first_btn_ms = t_now;
                        } else if ((ev.code == BTN_LEFT && st.right_down) ||
                                   (ev.code == BTN_RIGHT && st.left_down)) {
                            if ((t_now - st.first_btn_ms) <= cfg.combo_window_ms) {
                                st.combo_consumed_left = true;
                                st.combo_consumed_right = true;
                                toggle_cad_mode(uidev, &st, &cfg);
                                if (ev.code == BTN_LEFT) st.left_down = true;
                                if (ev.code == BTN_RIGHT) st.right_down = true;
                                continue;
                            }
                        }
                    }

                    if (ev.code == BTN_LEFT) {
                        st.left_down = pressed;
                        if (!pressed && st.combo_consumed_left) {
                            st.combo_consumed_left = false;
                            continue;
                        }
                    } else {
                        st.right_down = pressed;
                        if (!pressed && st.combo_consumed_right) {
                            st.combo_consumed_right = false;
                            continue;
                        }
                    }

                    if (!cfg.cad_mode) {
                        emit(uidev, ev.type, ev.code, ev.value);
                        continue;
                    }

                    if (ev.code == BTN_LEFT) {
                        if (st.left_down) {
                            end_orbit(uidev, &st.orbit_held, &st.in_slow_window,
                                      &st.orbit_dx, &st.orbit_dy,
                                      cfg.return_cursor, cfg.return_to_center, cfg.center_x, cfg.center_y);
                            if (!st.pan_held) {
                                emit(uidev, EV_KEY, BTN_RIGHT, 1);
                                st.pan_held = true;
                                st.pan_dx = 0;
                                st.pan_dy = 0;
                            }
                        } else if (st.pan_held) {
                            emit(uidev, EV_KEY, BTN_RIGHT, 0);
                            st.pan_held = false;
                            finish_cursor_action(uidev, &st.pan_dx, &st.pan_dy,
                                                 cfg.return_cursor, cfg.return_to_center,
                                                 cfg.center_x, cfg.center_y);
                        }
                    } else if (ev.code == BTN_RIGHT) {
                        st.esc_held = pressed;
                        emit(uidev, EV_KEY, KEY_ESC, ev.value);
                    }
                } else if (!cfg.cad_mode) {
                    emit(uidev, ev.type, ev.code, ev.value);
                } else if (ev.type == EV_REL) {
                    if (ev.code == REL_X || ev.code == REL_Y) {
                        int abs_v = (ev.value < 0) ? -ev.value : ev.value;
                        if (!st.left_down && !st.orbit_held) {
                            if (abs_v < cfg.move_threshold) {
                                continue;
                            }
                            emit(uidev, EV_KEY, BTN_LEFT, 1);
                            st.orbit_held = true;
                            st.in_slow_window = false;
                            st.orbit_dx = 0;
                            st.orbit_dy = 0;
                        } else if (st.orbit_held && !st.left_down) {
                            st.in_slow_window = false;
                        }

                        if (!st.left_down && st.orbit_held) {
                            st.last_move_ms = now_ms();
                            if (ev.code == REL_X) st.orbit_dx += ev.value;
                            else st.orbit_dy += ev.value;
                        } else if (st.pan_held) {
                            if (ev.code == REL_X) st.pan_dx += ev.value;
                            else st.pan_dy += ev.value;
                        }

                        emit(uidev, EV_REL, ev.code, ev.value);
                    } else if (ev.code == REL_WHEEL || ev.code == REL_WHEEL_HI_RES) {
                        emit(uidev, EV_REL, ev.code, ev.value);
                    }
                }
            } else if (rc == -EAGAIN) {
                break;
            } else {
                need_reopen = true;
                break;
            }
        }

        if (need_reopen) {
            fprintf(stderr, "Device disconnected, waiting for reconnect...\n");
            close_device(uidev, &st, &cfg);
        }
    }

    close_device(uidev, &st, &cfg);
    libevdev_uinput_destroy(uidev);
    libevdev_free(virt);
    return 0;
}
