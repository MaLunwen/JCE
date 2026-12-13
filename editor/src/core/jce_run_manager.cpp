/*
 * jce_run_manager.cpp  External game subprocess lifecycle.
 *
 * Thin wrapper around the engine's jce_process_* API.  All process /
 * pipe / kill plumbing lives in <jce/core/jce_process.h>; this file
 * keeps editor-specific concerns: console line buffering, graceful-
 * stop deadline, error-message strings.
 *
 * Threading: all public entry points are expected to be called from
 * the editor main thread.
 */

#include "jce_run_manager.h"

#include "jce_build_manager.h"
#include "jce_editor_config.h"
#include "jce_editor_project.h"
#include "jce_run_manager_internal.h"
#include "jce_project_build_target.h"
#include "jce_assetdb.h"
#include "ui/jce_editor_panels.h"

extern "C" {
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_process.h>
#include <jce/os/core/jce_timer.h>
}

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <jce/os/core/jce_defs.h>

namespace {

static bool do_spawn_now(const JceRunConfig *cfg);

#if JCE_PLATFORM_WINDOWS
static constexpr const char *kExeSuffix = ".exe";
#else
static constexpr const char *kExeSuffix = "";
#endif

/* Production existence predicate: a file OR a directory counts, which is what
 * the launcher accepts (a macOS .app is a directory). */
static bool path_exists(const std::string &p)
{
    if (p.empty()) return false;
    return jce_fs_host_exists_file(p.c_str()) ||
           jce_fs_host_exists_dir(p.c_str());
}

/* The same answer, in the shape jce_run_manager_resolve_path() injects. */
static bool run_path_exists(const std::string &p, void *)
{
    return path_exists(p);
}

/*
 * Resolve the user-configured executable path.
 *
 * This function only GATHERS: the saved config, the open project, the
 * platform's well-known output dirs.  Every ordering and string decision lives
 * in jce_run_manager_resolve.cpp, because this translation unit drags in
 * build_manager, assetdb, the panels and the console and therefore cannot be
 * compiled into a test.  The launch path had no test coverage at all before
 * that split -- see jce_run_manager_internal.h.
 */
static std::string resolve_executable(const std::string &configured)
{
    /* Per-platform "well-known build-preset output" DIRECTORIES, so the
     * default path (which targets one specific arch/variant) still finds the
     * binary when the user actually built a different variant.
     *
     * The binary's NAME is deliberately not in this list: it belongs to the
     * project, not to the editor.  Until 2026-08-27 every entry ended in one
     * game's name, so an editor opened on any other project went looking for
     * somebody else's executable and reported "not found" for the wrong
     * reason.  The name now comes from Project Settings > Build > CMake Target
     * and, failing that, jce_project.json's target_name. */
    static const char *kOutputDirs[] = {
#if JCE_PLATFORM_WINDOWS
        "build/desktop/windows-x64/release",
        "build/desktop/windows-x64/dist",
        "build/desktop/windows-x64/debug",
        "build/desktop/windows-arm64/release",
#elif JCE_PLATFORM_MACOS
        "build/desktop/macos-arm64",
        "build/desktop/macos-x64",
#elif JCE_PLATFORM_LINUX
        "build/desktop/linux-x64",
        "build/desktop/linux-arm64",
#endif
        nullptr,
    };

    JceRunResolveInputs in;
    in.configured = configured;
    in.exe_suffix = kExeSuffix;
    in.parents    = { ".", "..", "../..", "../../..", "../../../.." };
    const JceProject *project = jce_editor_project_get();
    const bool project_mode = project && !jce_editor_project_is_engine_workspace();
    if (!project_mode) {
        for (int i = 0; kOutputDirs[i]; ++i)
            in.output_dirs.push_back(kOutputDirs[i]);
    }

    /* Project Settings > Build > Output Dir + CMake Target.  build_output_path
     * used to be persisted by the panel and read by nothing, so a custom output
     * directory never influenced the launcher. */
    {
        JceEditorConfig ecfg;
        if (jce_editor_config_load(&ecfg)) {
            if (ecfg.build_output_path[0])
                in.build_output_path = ecfg.build_output_path;
            if (ecfg.game_target_name[0])
                in.target_name = ecfg.game_target_name;
        }
    }
    /* Explicit external target/path overrides retain priority. Ordinary
     * project defaults use the manifest's artifact name, not its CMake target
     * spelling, and the same native layout as Build/Pack. */
    if (project_mode) {
        const char *manifest_target = jce_project_build_initial_target(false,
            project->target_name, project->name, nullptr);
        if (in.target_name.empty()) in.target_name = manifest_target;
        const bool manifest_name = in.target_name == manifest_target;
        in.artifact_name = jce_project_build_exe_name(in.target_name,
            manifest_name ? project->output_exe : nullptr);
        const char *arch = jce_project_build_host_arch();
        if (project_mode && arch && project->project_root && project->project_root[0]) {
            const std::string build = jce_project_build_root(project->project_root,
                jce_project_build_host_platform(), arch);
            for (const char *variant : {"dist", "release", "debug"}) {
                in.project_artifacts.push_back(
                    jce_project_build_output_dir(build, variant) + "/" + in.artifact_name);
            }
        }
    } else if (in.target_name.empty() && project && project->target_name && project->target_name[0]) {
        in.target_name = project->target_name;
    }

    return jce_run_manager_resolve_path(in, run_path_exists, nullptr);
}

/* 2-second graceful-stop window before forcing termination. */
constexpr uint64_t STOP_TIMEOUT_MS = 2000;

struct RunManager {
    JceRunState state = JCE_RUN_IDLE;
    int         exit_code = 0;
    std::string last_error;
    uint64_t    stop_deadline_ms = 0;
    bool        force_stop_logged = false;

    JceProcess *process = nullptr;
    bool        capture_stdout = false;
    bool        capture_stderr = false;

    std::string stdout_partial;
    std::string stderr_partial;

    /* Async pre-launch repack state.  When the user clicks Run we
     * spawn a `cmake --build … --target PackGameAssets` first and
     * stash the pending spawn config; poll_process_state drives the
     * transition to RUNNING once the build completes. */
    JceRunConfig pending_cfg{};
    bool         has_pending = false;
    std::string  pending_preset;
};

RunManager g_run;

void copy_cstr(char *dst, size_t dst_size, const std::string &src)
{
    if (!dst || dst_size == 0) return;
    std::snprintf(dst, dst_size, "%s", src.c_str());
}

void log_line(JceConsoleLevel level, const std::string &text)
{
    jce_editor_console_log_level(level, "%s", text.c_str());
}

void set_error(const std::string &text)
{
    g_run.state = JCE_RUN_FAILED;
    g_run.last_error = text;
    log_line(JCE_CONSOLE_ERROR, "[run] " + text);
}

bool is_empty(const char *s) { return !s || s[0] == '\0'; }

void emit_lines(std::string &partial, const char *data, size_t len,
                JceConsoleLevel level)
{
    for (size_t i = 0; i < len; ++i) {
        char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') {
            if (!partial.empty()) {
                log_line(level, "[run] " + partial);
                partial.clear();
            }
        } else {
            partial.push_back(c);
        }
    }
}

void drain_stdout()
{
    if (!g_run.process || !g_run.capture_stdout) return;
    char buf[1024];
    for (;;) {
        size_t got = jce_process_read_stdout(g_run.process, buf, sizeof(buf));
        if (got == 0) break;
        emit_lines(g_run.stdout_partial, buf, got, JCE_CONSOLE_INFO);
    }
}

void drain_stderr()
{
    if (!g_run.process || !g_run.capture_stderr) return;
    char buf[1024];
    for (;;) {
        size_t got = jce_process_read_stderr(g_run.process, buf, sizeof(buf));
        if (got == 0) break;
        emit_lines(g_run.stderr_partial, buf, got, JCE_CONSOLE_ERROR);
    }
}

void flush_partial(std::string &partial, JceConsoleLevel level)
{
    if (!partial.empty()) {
        log_line(level, "[run] " + partial);
        partial.clear();
    }
}

void release_process()
{
    if (g_run.process) {
        jce_process_destroy(g_run.process);
        g_run.process = nullptr;
    }
    g_run.capture_stdout = false;
    g_run.capture_stderr = false;
    flush_partial(g_run.stdout_partial, JCE_CONSOLE_INFO);
    flush_partial(g_run.stderr_partial, JCE_CONSOLE_ERROR);
    g_run.force_stop_logged = false;
}

void poll_process_state()
{
    /* Async pre-launch repack: drive the build_manager and transition
     * to RUNNING (or FAILED) when it finishes.  Must come before the
     * RUNNING/STOPPING short-circuit below. */
    if (g_run.state == JCE_RUN_BUILDING) {
        jce_build_manager_poll();
        JceBuildStatus bs{};
        jce_build_manager_get_status(&bs);
        if (bs.state == JCE_BUILD_RUNNING) return;
        if (bs.state == JCE_BUILD_SUCCEEDED && g_run.has_pending) {
            log_line(JCE_CONSOLE_INFO,
                     "[run] asset repack done; launching game");
            JceRunConfig cfg = g_run.pending_cfg;
            g_run.has_pending = false;
            g_run.pending_cfg = JceRunConfig{};
            g_run.pending_preset.clear();
            g_run.state = JCE_RUN_IDLE;
            do_spawn_now(&cfg);
            return;
        }
        /* FAILED / unexpected — abort the queued launch. */
        g_run.has_pending = false;
        g_run.pending_cfg = JceRunConfig{};
        g_run.pending_preset.clear();
        set_error("asset repack failed; launch aborted");
        return;
    }

    if (g_run.state != JCE_RUN_RUNNING && g_run.state != JCE_RUN_STOPPING)
        return;

    drain_stdout();
    drain_stderr();

    if (g_run.state == JCE_RUN_STOPPING && g_run.process &&
        jce_time_ticks_ms() >= g_run.stop_deadline_ms) {
        if (!g_run.force_stop_logged) {
            log_line(JCE_CONSOLE_WARNING,
                     "[run] graceful stop timed out; forcing process termination");
            g_run.force_stop_logged = true;
        }
        jce_process_force_kill(g_run.process);
    }

    if (!g_run.process) return;

    int exit_code = 0;
    if (!jce_process_poll_exit(g_run.process, &exit_code))
        return;

    drain_stdout();
    drain_stderr();

    g_run.exit_code = exit_code;
    g_run.state = JCE_RUN_EXITED;
    g_run.last_error.clear();
    release_process();

    if (exit_code == 0)
        log_line(JCE_CONSOLE_INFO, "[run] game exited with code 0");
    else
        log_line(JCE_CONSOLE_ERROR,
                 "[run] game exited with code " + std::to_string(exit_code));
}

void cleanup_running_process()
{
    /* jce_process_destroy force-kills if still running. */
    release_process();
    g_run.state = JCE_RUN_IDLE;
    g_run.last_error.clear();
}

} // namespace

void jce_run_manager_init(void)
{
    g_run.state = JCE_RUN_IDLE;
    g_run.exit_code = 0;
    g_run.last_error.clear();
}

void jce_run_manager_shutdown(void)
{
    poll_process_state();
    cleanup_running_process();
}

void jce_run_manager_poll(void)
{
    poll_process_state();
}

bool jce_run_manager_start(const JceRunConfig *cfg)
{
    poll_process_state();

    if (!cfg) {
        set_error("cannot start game: missing run configuration");
        return false;
    }

    if (is_empty(cfg->executable_path)) {
        set_error("cannot start game: executable path is empty");
        return false;
    }

    if (jce_run_manager_is_running()) {
        log_line(JCE_CONSOLE_WARNING, "[run] game is already running");
        return false;
    }

    release_process();
    if (cfg->exact_build_artifact) return do_spawn_now(cfg);

    /* Always try to refresh the game PAK before launching so the
     * external ck.exe sees designer edits without a manual CLI step.
     * Two trigger modes:
     *   1. Engine workspace + configured build preset (legacy CK path).
     *   2. An editor project is open — build_manager dispatches
     *      scripts/build-project.bat against the project root.
     * Skip if another build is already in flight; fall through to
     * launching with the existing artefacts in that case. */
    JceEditorConfig ecfg{};
    bool have_preset = jce_editor_config_load(&ecfg) &&
                       ecfg.build_preset[0] != '\0';
    extern char s_current_project_root[512]; /* dialog_project.cpp */
    bool have_project = s_current_project_root[0] != '\0';
    if ((have_preset || have_project) && !jce_build_manager_is_running()) {
        const char *preset_arg = have_preset ? ecfg.build_preset : "";
        if (jce_build_manager_repack_game_assets(preset_arg)) {
            g_run.pending_cfg     = *cfg;
            g_run.has_pending     = true;
            g_run.pending_preset  = have_preset
                                        ? std::string(ecfg.build_preset)
                                        : std::string("project");
            g_run.state           = JCE_RUN_BUILDING;
            g_run.exit_code       = 0;
            g_run.last_error.clear();
            log_line(JCE_CONSOLE_INFO,
                     std::string("[run] auto-repacking assets before launch (") +
                     g_run.pending_preset + ")");
            return true;
        }
        log_line(JCE_CONSOLE_WARNING,
                 "[run] asset repack spawn failed; launching with existing PAK");
    } else if (have_preset || have_project) {
        log_line(JCE_CONSOLE_WARNING,
                 "[run] build in progress; launching with existing PAK");
    }

    return do_spawn_now(cfg);
}

namespace {
static bool do_spawn_now(const JceRunConfig *cfg)
{
    std::string resolved_exe = cfg->exact_build_artifact
        ? cfg->executable_path : resolve_executable(cfg->executable_path);
    std::string resolved_cwd = cfg->working_directory ? cfg->working_directory : "";
    if (!jce_fs_host_exists_file(resolved_exe.c_str())) {
        std::string msg = std::string("game executable not found: ") +
                          cfg->executable_path;
        if (resolved_exe != cfg->executable_path)
            msg += " (also tried: " + resolved_exe + ")";
        if (!cfg->exact_build_artifact)
            msg += " — set Preferences > Game > Executable Path";
        set_error(msg);
        return false;
    }
    /* If working dir is empty/missing, default to the directory containing
     * the resolved executable so the game can find its assets. */
    if (resolved_cwd.empty() || !path_exists(resolved_cwd)) {
        size_t slash = resolved_exe.find_last_of("/\\");
        if (slash != std::string::npos)
            resolved_cwd = resolved_exe.substr(0, slash);
    }

    JceProcessConfig pcfg{};
    pcfg.executable_path   = resolved_exe.c_str();
    pcfg.working_directory = resolved_cwd.empty() ? nullptr : resolved_cwd.c_str();

    /* Build the argv string. Start with whatever the caller asked for,
     * then append `--dev <project_assets_dir>` when the editor is in
     * dev mode and the project root resolves to a real assets folder.
     * Keeping this composition in one place avoids every Run UI having
     * to re-implement it. The buffer must outlive the spawn call. */
    std::string final_args = cfg->arguments ? cfg->arguments : "";
    JceEditorConfig dev_cfg{};
    if (!cfg->exact_build_artifact && jce_editor_config_load(&dev_cfg) &&
        dev_cfg.run_dev_mode) {
        const char *proj_root = jce_assetdb_get_root();
        if (proj_root && proj_root[0]) {
            std::string assets_dir = std::string(proj_root) + "/assets";
            if (path_exists(assets_dir)) {
                if (!final_args.empty()) final_args += ' ';
                final_args += "--dev \"";
                final_args += assets_dir;
                final_args += '"';
                log_line(JCE_CONSOLE_INFO,
                         std::string("[run] dev-mode: --dev ") + assets_dir);
            }
        }
    }
    pcfg.arguments         = final_args.empty() ? nullptr : final_args.c_str();
    pcfg.capture_stdout    = cfg->capture_stdout;
    pcfg.capture_stderr    = cfg->capture_stderr;

    JceProcess *proc = jce_process_spawn(&pcfg);
    if (!proc) {
        set_error(std::string("cannot start game: jce_process_spawn failed: ") +
                  resolved_exe);
        return false;
    }

    g_run.process        = proc;
    g_run.capture_stdout = cfg->capture_stdout;
    g_run.capture_stderr = cfg->capture_stderr;
    g_run.state          = JCE_RUN_RUNNING;
    g_run.exit_code      = 0;
    g_run.last_error.clear();
    g_run.force_stop_logged = false;

    log_line(JCE_CONSOLE_INFO,
             std::string("[run] started external game: ") + resolved_exe +
             (resolved_cwd.empty() ? std::string()
                                   : (std::string(" (cwd: ") + resolved_cwd + ")")));
    return true;
}
} // namespace

void jce_run_manager_request_stop(void)
{
    if (!jce_run_manager_is_running()) {
        log_line(JCE_CONSOLE_WARNING, "[run] no external game process is running");
        return;
    }

    bool ok = g_run.process && jce_process_request_stop(g_run.process);
    g_run.state = JCE_RUN_STOPPING;
    g_run.stop_deadline_ms = jce_time_ticks_ms() + STOP_TIMEOUT_MS;
    g_run.force_stop_logged = false;

    if (ok)
        log_line(JCE_CONSOLE_INFO, "[run] requested graceful game shutdown");
    else
        log_line(JCE_CONSOLE_WARNING,
                 "[run] graceful stop request failed; will force termination after timeout");
}

bool jce_run_manager_is_running(void)
{
    return g_run.state == JCE_RUN_RUNNING ||
           g_run.state == JCE_RUN_STOPPING ||
           g_run.state == JCE_RUN_BUILDING;
}

JceRunState jce_run_manager_state(void)
{
    return g_run.state;
}

void jce_run_manager_get_status(JceRunStatus *out_status)
{
    if (!out_status) return;
    out_status->state = g_run.state;
    out_status->running = jce_run_manager_is_running();
    out_status->exit_code = g_run.exit_code;
    copy_cstr(out_status->last_error, sizeof(out_status->last_error),
              g_run.last_error);
}
