package com.sanandroidas.game;

import android.app.Activity;
import android.content.Intent;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.Gravity;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowMetrics;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Runs the recompiled game: libma_host.so (sa-host built for Android) plus
 * the user's own libgta_sa_native.so, both packaged in this personal APK.
 *
 * Game data is never packaged: since 2026-12-11 it lives in
 * /storage/emulated/0/Android_unprotected/data/com.sanandroidas.game/game
 * (file-manager reachable, like the GTA SA Android unprotected layout),
 * with modloader/ and user/ beside it. That needs All-files access
 * (MANAGE_EXTERNAL_STORAGE), checked before the game starts. Every
 * precondition that fails is reported on screen and in logcat
 * (tag SanAndroidas, MA_GAME lines) instead of starting a host that
 * cannot run.
 */
public class GameActivity extends Activity implements SurfaceHolder.Callback, Runnable {
    private static final String TAG = "SanAndroidas";
    private static final long GAME_THREAD_STACK = 64L << 20;  // host/src/win32/sync.cpp kHostThreadStack

    // PadButton bit order (host/src/input/input_state.hpp).
    private static final int PAD_SOUTH = 0, PAD_EAST = 1, PAD_WEST = 2, PAD_NORTH = 3, PAD_LB = 4, PAD_RB = 5,
            PAD_LT = 6, PAD_RT = 7, PAD_BACK = 8, PAD_START = 9, PAD_LS = 10, PAD_RS = 11, PAD_UP = 12,
            PAD_DOWN = 13, PAD_LEFT = 14, PAD_RIGHT = 15;

    private static native void nativeSetDisplay(int width, int height, float density);
    private static native void nativeSetSurface(Object surface, int width, int height);
    private static native void nativeSetFocus(boolean focused);
    private static native void nativeKey(int keycode, boolean down, boolean repeat);
    private static native void nativeMouseMove(int x, int y);
    private static native void nativeMouseButton(int button, boolean down);
    private static native void nativeMouseWheel(int delta);
    private static native void nativePad(boolean connected, int buttons, float lx, float ly, float rx, float ry);
    // MENU-M0: the Diagnostics submenu persists toggles to this file, and the
    // FPS overlay visibility follows the diagnostics.fps_counter setting.
    private static native void nativeSetSettingsPath(String path);
    private static native boolean nativeFpsCounter();
    static native int nativeRun(String[] args);
    private static native float nativeFps();
    private static native String nativeRendererLabel();
    private static native int nativeTakeUiRequest();
    private static final int UI_REQUEST_IMPORT_DRIVER = 1;
    private static final int REQUEST_IMPORT_DRIVER = 0x4d41;
    private int goodFrames;
    private final long createdAtMs = android.os.SystemClock.elapsedRealtime();

    @Override
    protected void onActivityResult(int requestCode, int resultCode, android.content.Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQUEST_IMPORT_DRIVER && resultCode == RESULT_OK && data != null && data.getData() != null) {
            String err = DriverManager.importZip(this, data.getData());
            Log.i(TAG, err == null ? "[VKDRIVER] import ok (select it in MODERN > VULKAN DRIVERS; applies at next start)"
                                   : "[VKDRIVER] import rejected: " + err);
            android.widget.Toast.makeText(this, err == null ? "Driver imported. Select it, then restart the game."
                                                            : "Driver rejected: " + err,
                    android.widget.Toast.LENGTH_LONG).show();
        }
    }

    private static Thread sGameThread;
    private int panelW, panelH;

    // Android classic defaults. GTA San Androidas enables SilentPatch, Project2DFX,
    // the widescreen fixes and the trainer by default. The corrupted frames
    // once blamed on them were Adreno's native GLES driver (fixed by ANGLE);
    // optional effects stay off for the classic look and frame time, except
    // the widescreen aspect/FOV and HUD so a 16:9 screen is not a stretched
    // 4:3 picture (round radar, unstretched text).
    // --es args "--set key=value" is appended last, so it can re-enable any.
    private static final String[] CLASSIC_DEFAULTS = {
        "--set", "silentpatch.coloured_zone_names=false",
        "--set", "silentpatch.directional_from_sun=false",
        "--set", "silentpatch.true_invincibility=false",
        "--set", "silentpatch.minimal_hud=false",
        "--set", "silentpatch.sliding_mission_title=false",
        "--set", "silentpatch.sliding_odd_job_text=false",
        // 60 fps cap (applies when the game's own Frame Limiter menu option
        // is ON; OFF means uncapped, as in upstream SilentPatch), with the
        // high-fps physics fixes on. They only act above 30 fps, and the
        // limiter auto-clamps to 30 in schools/minigames (docs/modern/10).
        "--set", "silentpatch.frame_limit=60",
        "--set", "highfps.wheel_friction=true",
        "--set", "highfps.swimming=true",
        "--set", "widescreen.aspect_fov=true",
        "--set", "widescreen.cutscene_borders=off",
        "--set", "widescreen.cutscene_border_animation=false",
        "--set", "widescreen.hud=true",
        "--set", "widescreen.fullscreen_map=false",
        "--set", "project2dfx.distant_lights=false",
        "--set", "project2dfx.distant_light_shadows=false",
        "--set", "project2dfx.searchlights=false",
        "--set", "project2dfx.shadow_distance=1",
        "--set", "project2dfx.view_distance=0",
        "--set", "project2dfx.draw_distance=1",
        "--set", "project2dfx.detail_distance=1",
        "--set", "project2dfx.distant_traffic=off",
        "--set", "trainer.enabled=false",
    };

    private int padButtons;
    private int padAxisButtons;
    private float lx, ly, rx, ry;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // Load the host before checking game data, so a host that cannot load
        // in an app process (linker namespaces, missing system libraries) is
        // reported even on a phone without an imported game.
        String problem = null;
        if (!new File(getApplicationInfo().nativeLibraryDir, "libma_host.so").isFile()) {
            problem = "HOST_LIB_MISSING (build the APK with MA_ANDROID_HOST_LIB)";
        } else {
            try {
                System.loadLibrary("ma_host");
                Log.i(TAG, "MA_GAME status=HOST_LOADED");
            } catch (UnsatisfiedLinkError e) {
                problem = "HOST_LOAD_FAILED " + e.getMessage();
            }
        }
        if (problem == null && !hasAllFilesAccess()) {
            // Game data lives on shared storage now: without All-files access
            // every file check would fail and preflight would misleadingly
            // report GAME_DATA_MISSING. Fail with the real cause instead,
            // show how to fix it, and open the Settings page for this app.
            problem = "ALL_FILES_ACCESS_REQUIRED: game data is in "
                    + gameDir().getParent()
                    + " — allow All files access: Settings > Apps > GTA San Androidas > "
                    + "Allow access to manage all files, then relaunch the game.";
            Log.e(TAG, "MA_GAME status=" + problem);
            openAllFilesAccessSettings();
        }
        if (problem == null && needsMigration()) {
            // Game data still sits in the private files/game dir, but the
            // game now reads from Android_unprotected. Copy it in-app: the
            // app process itself is the only one that can read private files
            // AND write shared storage (run-as cannot write outside private
            // dirs at all on this HyperOS build — SELinux runas_app — so no
            // ADB/run-as copy can do this migration).
            TextView view = new TextView(this);
            view.setTextSize(14);
            view.setText("GTA San Androidas is moving game data to\n"
                    + "Android_unprotected/data/com.sanandroidas.game/\n"
                    + "(about 5 GB, please wait — do not close the app).\n"
                    + "Progress is in logcat (tag SanAndroidas, MIGRATE).");
            setContentView(view);
            new Thread(new MigrationRunner(this), "sa-migrate").start();
            return;
        }
        if (problem == null) {
            problem = preflight();
        }
        if (problem != null) {
            showProblem(problem);
            return;
        }
        startUiAndGame();
    }

    void showProblem(String problem) {
        Log.e(TAG, "MA_GAME status=" + problem);
        TextView view = new TextView(this);
        view.setTextSize(14);
        view.setText("GTA San Androidas cannot start the game:\n" + problem
                + "\n\nSee android/README.md (tools/android/import-game.sh).");
        setContentView(view);
    }

    // True when the external game dir is empty/missing but a complete
    // private copy still exists to migrate from.
    private boolean needsMigration() {
        return !new File(gameDir(), "gta_sa.exe").isFile()
                && new File(getFilesDir(), "game/gta_sa.exe").isFile();
    }

    // After a successful in-app migration: run the normal preflight
    // (native lib + external exe + asset extract) before starting.
    void continueAfterMigration() {
        String problem = preflight();
        if (problem != null) {
            showProblem(problem);
            return;
        }
        startUiAndGame();
    }

    void startUiAndGame() {
        WindowMetrics metrics = getWindowManager().getMaximumWindowMetrics();
        nativeSetDisplay(metrics.getBounds().width(), metrics.getBounds().height(),
                getResources().getDisplayMetrics().density);
        // The game is landscape: its native mode is the panel's long x short side.
        panelW = Math.max(metrics.getBounds().width(), metrics.getBounds().height());
        panelH = Math.min(metrics.getBounds().width(), metrics.getBounds().height());
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        surface.setFocusable(true);
        surface.setFocusableInTouchMode(true);
        FrameLayout root = new FrameLayout(this);
        root.addView(surface);
        root.addView(fpsOverlay(), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        setContentView(root);
        surface.requestFocus();
        hideSystemBars();
        // Custom Vulkan driver selection + crash-loop guard (docs/modern DRV):
        // sets MA_VK_DRIVER* env for the native loader before the game starts.
        DriverManager.earlyInit(this);
        startGame();
    }

    // On-screen FPS counter: presented frames per second measured by the
    // renderer, refreshed twice a second. `--es MA_FPS 0` hides it.
    private TextView fpsOverlay() {
        TextView fps = new TextView(this);
        fps.setTextColor(Color.YELLOW);
        fps.setShadowLayer(3f, 1f, 1f, Color.BLACK);
        fps.setTextSize(14);
        fps.setPadding(12, 6, 12, 6);
        fps.setFocusable(false);
        String flag = getIntent().getStringExtra("MA_FPS");
        if ("0".equals(flag)) {
            fps.setVisibility(android.view.View.GONE);
            return fps;
        }
        fpsView = fps;
        fpsHandler.post(this);
        return fps;
    }

    private TextView fpsView;
    private final Handler fpsHandler = new Handler(Looper.getMainLooper());

    @Override
    protected void onDestroy() {
        // MENU-M0: the overlay poll chain holds this activity; drop it so a
        // recreated activity (rotation, fold) does not poll twice or touch a
        // detached view. The game thread keeps running (sGameThread stays).
        fpsHandler.removeCallbacks(this);
        fpsView = null;
        super.onDestroy();
    }

    @Override
    public void run() {
        // MENU-M0: the overlay visibility follows diagnostics.fps_counter
        // (game thread writes it, this loop polls it twice a second).
        // MA_FPS=0 (debug/test hook) wins over the menu: the loop never starts.
        if (fpsView == null) {
            return;
        }
        boolean on = nativeFpsCounter();
        fpsView.setVisibility(on ? android.view.View.VISIBLE : android.view.View.GONE);
        float v = nativeFps();
        String api = on && v > 0 ? nativeRendererLabel() : "";
        fpsView.setText(on && v > 0
                ? String.format(java.util.Locale.ROOT, api.isEmpty() ? "%.0f FPS" : "%.0f FPS · %s", v, api)
                : "");
        if (v > 0) {
            goodFrames += (int) (v / 2);  // ~frames presented in this 500 ms tick
            DriverManager.noteGoodFrames(this, goodFrames);
        } else if (android.os.SystemClock.elapsedRealtime() - createdAtMs > 20000) {
            // The fps counter is fed by the GLES renderer only; with the native
            // Vulkan backend surviving 20 s after the driver loaded also proves
            // the custom driver did not crash-loop.
            DriverManager.noteGoodFrames(this, Integer.MAX_VALUE);
        }
        // Native menu requests (e.g. VULKAN DRIVERS -> IMPORT DRIVER).
        if (nativeTakeUiRequest() == UI_REQUEST_IMPORT_DRIVER) {
            DriverManager.openImportPicker(this, REQUEST_IMPORT_DRIVER);
        }
        fpsHandler.postDelayed(this, 500);
    }

    // Android_unprotected root: /storage/emulated/0/Android_unprotected/data/com.sanandroidas.game/
    // gameDir() is game/ under it; the host derives modloader/ and user/
    // from gameDir()'s parent, so they move with it automatically.
    // mod-settings.yaml, shadercache, sanandroidas/ manifest stay internal.
    private static File externalRoot() {
        return new File(Environment.getExternalStorageDirectory(),
                "Android_unprotected/data/com.sanandroidas.game");
    }

    File gameDir() { return new File(externalRoot(), "game"); }

    private static boolean hasAllFilesAccess() {
        if (!Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState())) {
            return false;
        }
        if (!Environment.isExternalStorageManager()) {
            return false;
        }
        // isExternalStorageManager() alone is NOT trustworthy on HyperOS: it
        // returns true when the AppOps mode is allow even though dumpsys
        // still says granted=false. Prove it with a real write in THIS
        // process — ADB/run-as cannot prove it, they run as runas_app and
        // cannot touch shared storage at all (Permission denied on every
        // shared path, toggle on or off).
        File probe = new File(externalRoot(), ".writetest");
        try {
            externalRoot().mkdirs();
            try (FileOutputStream out = new FileOutputStream(probe)) {
                out.write(1);
            }
            return probe.delete();
        } catch (Exception e) {
            Log.w(TAG, "MA_GAME all-files write test failed: " + e.getMessage());
            return false;
        } finally {
            probe.delete();
        }
    }

    private void openAllFilesAccessSettings() {
        try {
            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
            i.setData(Uri.parse("package:" + getPackageName()));
            startActivity(i);
        } catch (Exception e1) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            } catch (Exception e2) {
                Log.w(TAG, "MA_GAME cannot open All-files-access settings: " + e2.getMessage());
            }
        }
    }
    private File dataDir() { return new File(getFilesDir(), "sanandroidas"); }
    private File nativeLib() { return new File(getApplicationInfo().nativeLibraryDir, "libgta_sa_native.so"); }

    private String preflight() {
        if (!nativeLib().isFile()) {
            return "GAME_LIB_MISSING (build the APK with MA_ANDROID_GAME_LIB from your own gta_sa.exe)";
        }
        if (!new File(gameDir(), "gta_sa.exe").isFile()) {
            return "GAME_DATA_MISSING " + gameDir() + " (move files/game from the app's private files dir to "
                    + "Android_unprotected/data/com.sanandroidas.game/game, or run tools/android/import-game.sh <your game folder>)";
        }
        try {
            extractAssets("sanandroidas", dataDir());
        } catch (IOException e) {
            return "ASSET_EXTRACT_FAILED " + e.getMessage();
        }
        return null;
    }

    // Copies the GTA San Androidas manifest and mod-settings schema (project files,
    // not game data) from the APK to files/sanandroidas so the host reads them
    // with plain file I/O. Overwritten on every start to follow APK updates.
    private void extractAssets(String path, File target) throws IOException {
        AssetManager assets = getAssets();
        String[] children = assets.list(path);
        if (children == null || children.length == 0) {
            try (InputStream in = assets.open(path); OutputStream out = new FileOutputStream(target)) {
                byte[] buffer = new byte[65536];
                int n;
                while ((n = in.read(buffer)) > 0) {
                    out.write(buffer, 0, n);
                }
            }
            return;
        }
        if (!target.isDirectory() && !target.mkdirs()) {
            throw new IOException("cannot create " + target);
        }
        for (String child : children) {
            extractAssets(path + "/" + child, new File(target, child));
        }
    }

    private void startGame() {
        if (sGameThread != null) {
            return;  // Activity recreated (rotation, fold): the game keeps running.
        }
        List<String> args = new ArrayList<>();
        args.add("--game");
        args.add(gameDir().getPath());
        args.add("--native");
        args.add(nativeLib().getPath());
        // Defaults for the Android build: straight to the game's own loading
        // screen (no logo/title movies). The frame limit comes from
        // CLASSIC_DEFAULTS (30, the physics-safe rate; docs/modern/10-fps-pacing.md).
        args.add("--skip-intro");
        args.add("--set");
        args.add("native.skip_logos=true");
        // Boot at the live panel size (docs/modern RES). This also pins the
        // Display > Resolution list: the game stores its choice as an index
        // into that list in gta_sa.set and re-applies it at boot, so the
        // list must be identical on every launch. The saved choice wins over
        // this default without a restart; `--es args "--resolution WxH"`
        // (appended later) overrides it for one boot.
        if (panelW > 0 && panelH > 0) {
            args.add("--resolution");
            args.add(panelW + "x" + panelH);
        }
        // CLASSIC_DEFAULTS are FIRST-BOOT defaults, not overrides: the host
        // applies every --set after loading mod-settings.yaml (mod_settings.cpp),
        // so injecting them on every launch silently overwrote saved choices
        // (reported by the user for project2dfx.draw_distance). Only inject the
        // keys the saved file does not contain; anything the user saved wins.
        // Explicit --es args "--set k=v" is appended below and still wins.
        File userSettings = new File(getFilesDir(), "mod-settings.yaml");
        Set<String> savedKeys = new HashSet<>();
        if (userSettings.isFile()) {
            try (BufferedReader r = new BufferedReader(new FileReader(userSettings))) {
                String line;
                while ((line = r.readLine()) != null) {
                    int eq = line.indexOf('=');
                    if (eq > 0) savedKeys.add(line.substring(0, eq).trim());
                }
            } catch (IOException ignored) {
                // unreadable file: keep the classic defaults for this boot
            }
        }
        for (int i = 0; i < CLASSIC_DEFAULTS.length; i += 2) {
            String kv = CLASSIC_DEFAULTS[i + 1];
            String key = kv.substring(0, kv.indexOf('='));
            if (savedKeys.contains(key)) continue;
            args.add(CLASSIC_DEFAULTS[i]);
            args.add(kv);
        }
        File manifest = new File(dataDir(), "manifest");
        if (manifest.isDirectory()) {
            args.add("--manifest");
            args.add(manifest.getPath());
        }
        File schema = new File(dataDir(), "mods/settings.yaml");
        if (schema.isFile()) {
            args.add("--settings-schema");
            args.add(schema.getPath());
            args.add("--settings");
            args.add(new File(getFilesDir(), "mod-settings.yaml").getPath());
        }
        // MENU-M0: registers the same file for the in-game menu saver, which
        // persists Diagnostics toggles without going through argv.
        nativeSetSettingsPath(new File(getFilesDir(), "mod-settings.yaml").getPath());
        // Debug/test hook: adb shell am start ... --es args "--capture-frames 1,60 ..."
        // appends sa-host options (split on spaces) without rebuilding the APK.
        String extra = getIntent().getStringExtra("args");
        if (extra != null && !extra.trim().isEmpty()) {
            for (String a : extra.trim().split("\\s+")) {
                args.add(a.replace("@files", getFilesDir().getPath()));
            }
        }
        try {
            // Linked GL program binaries (renderer_gles.cpp), kept across runs.
            android.system.Os.setenv("MA_SHADER_CACHE", new File(getFilesDir(), "shadercache").getPath(), true);
            // adb shell run-as com.sanandroidas.game touch files/trace_now
            android.system.Os.setenv("MA_TRACE_TRIGGER", new File(getFilesDir(), "trace_now").getPath(), true);
            // Runtime self-diagnostic: the host writes [GLITCH]/[DIAG] lines to
            // logcat while the game runs (docs/selfdiag.md). MA_GLITCH_PROBE=0
            // disables it; MA_GLITCH_EVERY=N changes the sampling period (6).
            android.system.Os.setenv("MA_GLITCH_PROBE", "0", true);  // diagnostic only: costs fps and writes PNGs
            android.system.Os.setenv("MA_GLITCH_EVERY", "6", true);
            // Optional A/B overrides, e.g. `am start ... --es MA_GLITCH_EVERY 1`.
            // The intent extra uses the same name as the host env var.
            String[] abKeys = {"MA_GLITCH_PROBE", "MA_GLITCH_EVERY", "MA_RENDERER", "MA_VK_VALIDATION", "MA_UPSCALE_DIAG"};
            for (String key : abKeys) {
                String v = getIntent().getStringExtra(key);
                if (v != null && !v.isEmpty()) {
                    android.system.Os.setenv(key, v, true);
                }
            }
        } catch (android.system.ErrnoException e) {
            Log.w(TAG, "MA_SHADER_CACHE not set: " + e.getMessage());
        }
        final String[] argv = args.toArray(new String[0]);
        Log.i(TAG, "MA_GAME status=STARTING args=" + String.join(" ", argv));
        // Top-level helper classes, not lambdas or inner classes: the APK is
        // built with javac against android.jar (no LambdaMetafactory) and the
        // pinned d8 (build-tools 34) fails on JDK 27 inner-class metadata.
        sGameThread = new Thread(null, new GameRunner(this, argv), "sa-game", GAME_THREAD_STACK);
        sGameThread.start();
    }

    private void hideSystemBars() {
        // Draw over the camera cutout too, so the surface is the whole panel
        // and matches the native mode (2400x1080 instead of 2313x1080 on the
        // V2244). HUD elements avoid the hole through hud.safe_margin.
        android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setAttributes(lp);
        getWindow().setDecorFitsSystemWindows(false);
        WindowInsetsController controller = getWindow().getInsetsController();
        if (controller != null) {
            controller.hide(WindowInsets.Type.systemBars());
            controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {}

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        nativeSetSurface(holder.getSurface(), width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeSetSurface(null, 0, 0);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (sGameThread != null) {
            nativeSetFocus(true);
        }
    }

    @Override
    protected void onPause() {
        if (sGameThread != null) {
            nativeSetFocus(false);
            // MENU-M0: a pause while a touch is held delivers no UP, so the
            // host would keep the button down; release it explicitly.
            nativeMouseButton(0, false);
        }
        super.onPause();
    }

    private static boolean isPad(InputDevice device) {
        if (device == null) {
            return false;
        }
        int s = device.getSources();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private static int padBit(int keycode) {
        switch (keycode) {
            case KeyEvent.KEYCODE_BUTTON_A: return PAD_SOUTH;
            case KeyEvent.KEYCODE_BUTTON_B: return PAD_EAST;
            case KeyEvent.KEYCODE_BUTTON_X: return PAD_WEST;
            case KeyEvent.KEYCODE_BUTTON_Y: return PAD_NORTH;
            case KeyEvent.KEYCODE_BUTTON_L1: return PAD_LB;
            case KeyEvent.KEYCODE_BUTTON_R1: return PAD_RB;
            case KeyEvent.KEYCODE_BUTTON_L2: return PAD_LT;
            case KeyEvent.KEYCODE_BUTTON_R2: return PAD_RT;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return PAD_BACK;
            case KeyEvent.KEYCODE_BUTTON_START: return PAD_START;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return PAD_LS;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return PAD_RS;
            case KeyEvent.KEYCODE_DPAD_UP: return PAD_UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return PAD_DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return PAD_LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return PAD_RIGHT;
            default: return -1;
        }
    }

    private void sendPad() {
        nativePad(true, padButtons | padAxisButtons, lx, ly, rx, ry);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (sGameThread == null) {
            return super.dispatchKeyEvent(event);
        }
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        if (event.getAction() != KeyEvent.ACTION_DOWN && event.getAction() != KeyEvent.ACTION_UP) {
            return super.dispatchKeyEvent(event);
        }
        if (isPad(event.getDevice())) {
            int bit = padBit(event.getKeyCode());
            if (bit >= 0) {
                padButtons = down ? (padButtons | (1 << bit)) : (padButtons & ~(1 << bit));
                sendPad();
                return true;
            }
        }
        int code = event.getKeyCode();
        if (code == KeyEvent.KEYCODE_VOLUME_UP || code == KeyEvent.KEYCODE_VOLUME_DOWN) {
            return super.dispatchKeyEvent(event);
        }
        nativeKey(code, down, event.getRepeatCount() > 0);
        return true;
    }

    private static float deadzone(float v) { return Math.abs(v) < 0.08f ? 0f : v; }

    // MENU-M0 touch bridge: the game (including its menus) only understands a
    // mouse, so first-pointer touch down/move/up feeds the existing
    // nativeMouseMove/nativeMouseButton path. This also fixes vanilla menu
    // navigation on the touch-only V2244; the gamepad and keyboard paths are
    // untouched.
    @Override
    public boolean dispatchTouchEvent(MotionEvent e) {
        if (sGameThread != null) {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    nativeMouseMove((int) e.getX(), (int) e.getY());
                    nativeMouseButton(0, true);
                    return true;
                case MotionEvent.ACTION_MOVE:
                    nativeMouseMove((int) e.getX(), (int) e.getY());
                    return true;
                case MotionEvent.ACTION_POINTER_DOWN:
                    // MENU-M0: menus are tap-based; a second finger's tap also
                    // moves the cursor (drags keep following pointer 0).
                    nativeMouseMove((int) e.getX(), (int) e.getY());
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    nativeMouseButton(0, false);
                    return true;
                default:
                    break;
            }
        }
        return super.dispatchTouchEvent(e);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (sGameThread == null) {
            return super.dispatchGenericMotionEvent(e);
        }
        if (isPad(e.getDevice()) && e.getAction() == MotionEvent.ACTION_MOVE) {
            // GameController convention on the host: +y is up; Android axes are +down.
            lx = deadzone(e.getAxisValue(MotionEvent.AXIS_X));
            ly = -deadzone(e.getAxisValue(MotionEvent.AXIS_Y));
            rx = deadzone(e.getAxisValue(MotionEvent.AXIS_Z));
            ry = -deadzone(e.getAxisValue(MotionEvent.AXIS_RZ));
            float lt = Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE));
            float rt = Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS));
            float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X);
            float hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            int axis = 0;
            if (lt > 0.5f) axis |= 1 << PAD_LT;
            if (rt > 0.5f) axis |= 1 << PAD_RT;
            if (hx < -0.5f) axis |= 1 << PAD_LEFT;
            if (hx > 0.5f) axis |= 1 << PAD_RIGHT;
            if (hy < -0.5f) axis |= 1 << PAD_UP;
            if (hy > 0.5f) axis |= 1 << PAD_DOWN;
            padAxisButtons = axis;
            sendPad();
            return true;
        }
        if (e.isFromSource(InputDevice.SOURCE_MOUSE)) {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_HOVER_MOVE:
                case MotionEvent.ACTION_MOVE:
                    nativeMouseMove((int) e.getX(), (int) e.getY());
                    return true;
                case MotionEvent.ACTION_BUTTON_PRESS:
                case MotionEvent.ACTION_BUTTON_RELEASE:
                    boolean press = e.getActionMasked() == MotionEvent.ACTION_BUTTON_PRESS;
                    int b = e.getActionButton();
                    int button = b == MotionEvent.BUTTON_SECONDARY ? 1 : b == MotionEvent.BUTTON_TERTIARY ? 2 : 0;
                    nativeMouseButton(button, press);
                    return true;
                case MotionEvent.ACTION_SCROLL:
                    nativeMouseWheel(Math.round(e.getAxisValue(MotionEvent.AXIS_VSCROLL) * 120));
                    return true;
                default:
                    break;
            }
        }
        return super.dispatchGenericMotionEvent(e);
    }
}

final class GameRunner implements Runnable {
    private final Activity activity;
    private final String[] argv;

    GameRunner(Activity activity, String[] argv) {
        this.activity = activity;
        this.argv = argv;
    }

    @Override
    public void run() {
        int rc = GameActivity.nativeRun(argv);
        Log.i("SanAndroidas", "MA_GAME status=HOST_EXITED rc=" + rc);
        activity.runOnUiThread(new ActivityFinisher(activity));
    }
}

final class ActivityFinisher implements Runnable {
    private final Activity activity;

    ActivityFinisher(Activity activity) {
        this.activity = activity;
    }

    @Override
    public void run() {
        activity.finish();
    }
}

// One-time migration: private files/game (+ files/user, files/modloader
// when present) -> Android_unprotected/data/com.sanandroidas.game/.
// Runs on a background thread because it copies ~5 GB. The source is
// NEVER deleted; on any failure the partial destination is removed so a
// half-copied game can never pass preflight.
final class MigrationRunner implements Runnable {
    private static final String TAG = "SanAndroidas";
    private static final String[] CRITICAL = {
        "models/gta3.img", "anim/cuts.img", "audio/streams/co",
    };

    private final GameActivity activity;
    private int copiedFiles;

    MigrationRunner(GameActivity activity) {
        this.activity = activity;
    }

    @Override
    public void run() {
        String error = null;
        try {
            File srcGame = new File(activity.getFilesDir(), "game");
            File dstGame = activity.gameDir();
            Log.i(TAG, "MIGRATE start src=" + srcGame + " dst=" + dstGame);
            long[] src = countTree(srcGame);
            Log.i(TAG, "MIGRATE src files=" + src[0] + " bytes=" + src[1]);
            copyTree(srcGame, dstGame);
            copyIfExists(new File(activity.getFilesDir(), "user"),
                    new File(dstGame.getParentFile(), "user"));
            copyIfExists(new File(activity.getFilesDir(), "modloader"),
                    new File(dstGame.getParentFile(), "modloader"));
            long[] dst = countTree(dstGame);
            Log.i(TAG, "MIGRATE dst files=" + dst[0] + " bytes=" + dst[1]);
            if (src[0] != dst[0] || src[1] != dst[1]) {
                throw new IOException("MIGRATE verify failed: src files=" + src[0]
                        + " bytes=" + src[1] + " vs dst files=" + dst[0]
                        + " bytes=" + dst[1]);
            }
            for (String rel : CRITICAL) {
                String a = sha256(new File(srcGame, rel));
                String b = sha256(new File(dstGame, rel));
                Log.i(TAG, "MIGRATE sha " + rel + " src=" + a + " dst=" + b);
                if (!a.equals(b)) {
                    throw new IOException("MIGRATE sha mismatch: " + rel);
                }
            }
            Log.i(TAG, "MIGRATE_OK files=" + dst[0] + " bytes=" + dst[1]);
        } catch (Exception e) {
            error = "MIGRATE_FAILED: " + e.getMessage()
                    + " (old data in files/game was NOT deleted; retry by relaunching)";
            Log.e(TAG, "MA_GAME status=" + error);
            try {
                deleteTree(activity.gameDir());
            } catch (Exception ignored) {
            }
        }
        activity.runOnUiThread(new MigrationDone(activity, error));
    }

    private void copyIfExists(File src, File dst) throws IOException {
        if (src.isDirectory()) {
            copyTree(src, dst);
        }
    }

    private void copyTree(File src, File dst) throws IOException {
        if (src.isDirectory()) {
            if (!dst.mkdirs() && !dst.isDirectory()) {
                throw new IOException("cannot create dir " + dst);
            }
            File[] kids = src.listFiles();
            if (kids != null) {
                for (File kid : kids) {
                    copyTree(kid, new File(dst, kid.getName()));
                }
            }
            return;
        }
        try (InputStream in = new FileInputStream(src);
             OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
        }
        copiedFiles++;
        if (copiedFiles % 200 == 0) {
            Log.i(TAG, "MIGRATE copied " + copiedFiles + " files so far");
        }
    }

    private static long[] countTree(File root) {
        long[] out = new long[2];
        countInto(root, out);
        return out;
    }

    private static void countInto(File f, long[] out) {
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File kid : kids) {
                    countInto(kid, out);
                }
            }
            return;
        }
        out[0]++;
        out[1] += f.length();
    }

    private static String sha256(File f) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        try (InputStream in = new FileInputStream(f)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) {
                md.update(buf, 0, n);
            }
        }
        StringBuilder sb = new StringBuilder();
        for (byte b : md.digest()) {
            sb.append(String.format("%02x", b));
        }
        return sb.toString();
    }

    private static void deleteTree(File f) {
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File kid : kids) {
                    deleteTree(kid);
                }
            }
        }
        f.delete();
    }
}

final class MigrationDone implements Runnable {
    private final GameActivity activity;
    private final String error;

    MigrationDone(GameActivity activity, String error) {
        this.activity = activity;
        this.error = error;
    }

    @Override
    public void run() {
        if (error != null) {
            activity.showProblem(error);
            return;
        }
        activity.continueAfterMigration();
    }
}
