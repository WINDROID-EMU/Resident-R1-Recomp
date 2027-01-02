package org.recomp3ds.rev;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.app.AlarmManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.system.Os;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.JavascriptInterface;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;
import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * SDL3's activity for the Resident Evil Revelations recompilation.
 * Hosts the HTML/WebView options overlay opened via Android's Back button.
 */
public class RevActivity extends SDLActivity {
    private static final String PREFS_NAME = "rev_options_prefs";
    private static final String KEY_DRIVER_NAME = "driver_name";
    private static final String KEY_CONTROLS_JSON = "controls_json";
    private static final int REQ_PICK_DRIVER = 2001;
    private static final String[] GROUP_KEYS = {
            "shoulders-left", "shoulders-right", "circle-pad", "dpad", "cstick", "abxy", "sys"
    };
    private static final float[] DEFAULT_GX = {0.03f, 0.79f, 0.05f, 0.06f, 0.78f, 0.78f, 0.41f};
    private static final float[] DEFAULT_GY = {0.04f, 0.04f, 0.30f, 0.65f, 0.25f, 0.50f, 0.90f};

    private WebView optionsWebView;
    private boolean optionsOpen = false;
    private ValueCallback<Uri[]> filePathCallback;

    private static native void nativeSetPaused(boolean paused);
    private static native void nativeSetTouchEdit(boolean on);
    private static native void nativeSetHudEdit(boolean on);
    private static native String nativeGetSettingsJson();
    private static native void nativeApplySettings(
            int renderer, int scale, int texFilter, boolean showFps, int pip, int pipSize, int hud,
            int volume, int speed, int aimSpeed, boolean freeCamera, boolean cameraInvertY, boolean autoBackup,
            int mapSize, int mapOpacity, int msaa, int aniso, int fov,
            boolean gfxFog, int gfxMipBias, int gfxBrightness, boolean gfxVsync);
    private static native void nativeApplyTouchConfig(
            boolean custom, float scale, float opacity, float[] xs, float[] ys);
    private static native void nativeApplyCheats(
            boolean infAmmo, boolean noReload, boolean infHealth, boolean godMode,
            boolean allWeapons, boolean allKeys, boolean infHerbs, boolean infGrenades,
            boolean infBp, boolean infScanner, boolean infOxygen, boolean oneHitKill);

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        try {
            File rev1 = new File(Environment.getExternalStorageDirectory(), "REV1");
            if (!rev1.exists()) {
                rev1.mkdirs();
            }
            Os.setenv("REV_ROOT_DIR", rev1.getAbsolutePath(), true);
        } catch (Throwable ignored) {
        }

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String savedDriver = prefs.getString(KEY_DRIVER_NAME, "");
        if (!savedDriver.isEmpty() && new File(new File(getFilesDir(), "drivers"), savedDriver).isFile()) {
            try {
                Os.setenv("REV_VULKAN_DRIVER_NAME", savedDriver, true);
            } catch (Throwable ignored) {
            }
        }

        super.onCreate(savedInstanceState);
        setupOptionsOverlay();
        applySavedTouchConfig();
    }

    @SuppressLint("SetJavaScriptEnabled")
    private void setupOptionsOverlay() {
        optionsWebView = new WebView(this);
        optionsWebView.setVisibility(View.GONE);
        optionsWebView.setBackgroundColor(0xFF04090C);
        WebSettings ws = optionsWebView.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setDomStorageEnabled(true);
        ws.setAllowFileAccess(true);

        optionsWebView.addJavascriptInterface(new AndroidBridge(), "AndroidBridge");
        optionsWebView.setWebViewClient(new WebViewClient() {
            @Override
            public void onPageFinished(WebView view, String url) {
                syncStateToWebView();
            }
        });
        optionsWebView.setWebChromeClient(new WebChromeClient() {
            @Override
            public boolean onShowFileChooser(WebView webView, ValueCallback<Uri[]> callback,
                                             FileChooserParams fileChooserParams) {
                if (filePathCallback != null) {
                    filePathCallback.onReceiveValue(null);
                }
                filePathCallback = callback;
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                startActivityForResult(intent, REQ_PICK_DRIVER);
                return true;
            }
        });

        optionsWebView.loadUrl("file:///android_asset/options.html");
        if (mLayout != null) {
            mLayout.addView(optionsWebView, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        } else {
            addContentView(optionsWebView, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQ_PICK_DRIVER) {
            Uri uri = (resultCode == Activity.RESULT_OK && data != null) ? data.getData() : null;
            if (uri != null) {
                installDriverFromUri(uri);
            }
            if (filePathCallback != null) {
                filePathCallback.onReceiveValue(uri != null ? new Uri[] { uri } : null);
                filePathCallback = null;
            }
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }

    private void installDriverFromUri(Uri uri) {
        try {
            String name = queryDisplayName(uri);
            File driversDir = new File(getFilesDir(), "drivers");
            if (!driversDir.exists()) {
                driversDir.mkdirs();
            }
            String installedName = null;
            if (name != null && name.toLowerCase().endsWith(".zip")) {
                try (InputStream is = getContentResolver().openInputStream(uri);
                     ZipInputStream zis = new ZipInputStream(is)) {
                    ZipEntry entry;
                    while ((entry = zis.getNextEntry()) != null) {
                        if (!entry.isDirectory() && entry.getName().toLowerCase().endsWith(".so")) {
                            installedName = new File(entry.getName()).getName();
                            File out = new File(driversDir, installedName);
                            try (FileOutputStream fos = new FileOutputStream(out)) {
                                byte[] buf = new byte[16384];
                                int n;
                                while ((n = zis.read(buf)) > 0) {
                                    fos.write(buf, 0, n);
                                }
                            }
                            break;
                        }
                    }
                }
            } else {
                installedName = (name != null && !name.isEmpty()) ? new File(name).getName() : "custom_driver.so";
                File out = new File(driversDir, installedName);
                try (InputStream is = getContentResolver().openInputStream(uri);
                     FileOutputStream fos = new FileOutputStream(out)) {
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = is.read(buf)) > 0) {
                        fos.write(buf, 0, n);
                    }
                }
            }
            if (installedName != null) {
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                        .edit()
                        .putString(KEY_DRIVER_NAME, installedName)
                        .apply();
                final String msg = "Driver instalado: " + installedName + " (reinicie para aplicar)";
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        Toast.makeText(RevActivity.this, msg, Toast.LENGTH_LONG).show();
                        syncStateToWebView();
                    }
                });
            }
        } catch (Throwable t) {
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    Toast.makeText(RevActivity.this, "Erro ao carregar driver", Toast.LENGTH_SHORT).show();
                }
            });
        }
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int idx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) return c.getString(idx);
            }
        } catch (Throwable ignored) {
        }
        return uri.getLastPathSegment();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            if (event.getAction() == KeyEvent.ACTION_UP) {
                toggleOptionsOverlay();
            }
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public void onBackPressed() {
        toggleOptionsOverlay();
    }

    private void toggleOptionsOverlay() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (optionsWebView == null) return;
                optionsOpen = !optionsOpen;
                try {
                    nativeSetPaused(optionsOpen);
                } catch (Throwable ignored) {
                }
                if (optionsOpen) {
                    syncStateToWebView();
                    optionsWebView.setVisibility(View.VISIBLE);
                    optionsWebView.bringToFront();
                    optionsWebView.requestFocus();
                } else {
                    optionsWebView.setVisibility(View.GONE);
                }
            }
        });
    }

    private void syncStateToWebView() {
        if (optionsWebView == null) return;
        try {
            String rtJson = nativeGetSettingsJson();
            JSONArray drivers = new JSONArray();
            File driversDir = new File(getFilesDir(), "drivers");
            if (driversDir.isDirectory()) {
                File[] files = driversDir.listFiles();
                if (files != null) {
                    for (File f : files) {
                        if (f.isFile() && f.getName().endsWith(".so")) {
                            JSONObject o = new JSONObject();
                            o.put("value", f.getName());
                            o.put("label", f.getName());
                            drivers.put(o);
                        }
                    }
                }
            }
            String activeDriver = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_DRIVER_NAME, "");
            String hudSchema = "["
                    + "{\"id\":\"show_fps\",\"label\":\"Contador de FPS\",\"desc\":\"Exibe a taxa de quadros no canto da tela\",\"type\":\"toggle\",\"default\":false},"
                    + "{\"id\":\"pip\",\"label\":\"Tela Secundária (PiP)\",\"desc\":\"Exibição da tela inferior sobre a tela principal\",\"type\":\"select\",\"default\":\"0\",\"options\":[{\"value\":\"0\",\"label\":\"Desligada\"},{\"value\":\"1\",\"label\":\"Ao atualizar\"},{\"value\":\"2\",\"label\":\"Sempre\"}]},"
                    + "{\"id\":\"pip_size\",\"label\":\"Tamanho do PiP\",\"desc\":\"Altura da tela secundária em porcentagem\",\"type\":\"slider\",\"min\":15,\"max\":80,\"unit\":\"%\",\"default\":38},"
                    + "{\"id\":\"hud\",\"label\":\"HUD sobre a tela\",\"desc\":\"Elementos do perfil sobre a tela superior\",\"type\":\"select\",\"default\":\"1\",\"options\":[{\"value\":\"0\",\"label\":\"Desligado\"},{\"value\":\"1\",\"label\":\"Quando tela inferior oculta\"},{\"value\":\"2\",\"label\":\"Sempre\"}]},"
                    + "{\"id\":\"volume\",\"label\":\"Volume\",\"desc\":\"Volume geral do áudio do jogo\",\"type\":\"slider\",\"min\":0,\"max\":100,\"unit\":\"%\",\"default\":100},"
                    + "{\"id\":\"speed\",\"label\":\"Velocidade do Jogo\",\"desc\":\"Porcentagem do clock original do 3DS\",\"type\":\"slider\",\"min\":50,\"max\":200,\"unit\":\"%\",\"default\":100},"
                    + "{\"id\":\"aim_speed\",\"label\":\"Sensibilidade da Mira\",\"desc\":\"Velocidade ao mirar com analógico/toque\",\"type\":\"slider\",\"min\":25,\"max\":400,\"unit\":\"%\",\"default\":100},"
                    + "{\"id\":\"free_camera\",\"label\":\"Câmera Livre\",\"desc\":\"Analógico direito controla a câmera\",\"type\":\"toggle\",\"default\":true},"
                    + "{\"id\":\"camera_invert_y\",\"label\":\"Inverter Eixo Y\",\"desc\":\"Inverte o eixo vertical da câmera\",\"type\":\"toggle\",\"default\":false},"
                    + "{\"id\":\"auto_backup\",\"label\":\"Backup Automático\",\"desc\":\"Faz backup do save ao iniciar o jogo\",\"type\":\"toggle\",\"default\":true}"
                    + "]";

            String savedControls = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_CONTROLS_JSON, "");
            final String js = "try{var _d=" + rtJson + ";"
                    + "if(window.setResolutions)setResolutions(_d.resolutions||[]);"
                    + "if(window.setTextureFilters)setTextureFilters(_d.textureFilters||[]);"
                    + "if(window.setDrivers)setDrivers(" + drivers.toString() + ");"
                    + "if(window.setHudSchema)setHudSchema(" + hudSchema + ");"
                    + "_d.video=_d.video||{};_d.video.driver=" + JSONObject.quote(activeDriver.isEmpty() ? "system" : activeDriver) + ";"
                    + "if(window.setRuntimeState)setRuntimeState(_d);"
                    + (savedControls.isEmpty() ? "" : "if(window.setRuntimeControls)setRuntimeControls(" + savedControls + ");")
                    + "}catch(e){}";
            optionsWebView.post(new Runnable() {
                @Override
                public void run() {
                    optionsWebView.evaluateJavascript(js, null);
                }
            });
        } catch (Throwable ignored) {
        }
    }

    private void applySavedTouchConfig() {
        String raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_CONTROLS_JSON, "");
        if (raw.isEmpty()) return;
        try {
            applyTouchJson(new JSONObject(raw));
        } catch (Throwable ignored) {
        }
    }

    private void applyTouchJson(JSONObject controls) {
        try {
            float scale = (float) controls.optDouble("scale", 1.0);
            float opacity = (float) controls.optDouble("opacity", 0.78);
            if (scale > 2.0f) scale /= 100.0f;      // legacy percent values
            if (opacity > 1.5f) opacity /= 100.0f;
            float[] xs = DEFAULT_GX.clone();
            float[] ys = DEFAULT_GY.clone();
            JSONObject pos = controls.optJSONObject("positions");
            if (pos != null) {
                for (int i = 0; i < GROUP_KEYS.length; i++) {
                    JSONObject g = pos.optJSONObject(GROUP_KEYS[i]);
                    if (g != null) {
                        xs[i] = (float) g.optDouble("x", DEFAULT_GX[i]);
                        ys[i] = (float) g.optDouble("y", DEFAULT_GY[i]);
                    }
                }
            }
            nativeApplyTouchConfig(true, scale, opacity, xs, ys);
        } catch (Throwable ignored) {
        }
    }

    /** Called from native code when the player saves the live in-game controls editor. */
    public void saveControlsFromNative(final float scale, final float opacity, final float[] xs, final float[] ys) {
        try {
            JSONObject controls = new JSONObject();
            controls.put("scale", (double) scale);
            controls.put("opacity", (double) opacity);
            JSONObject pos = new JSONObject();
            for (int i = 0; i < GROUP_KEYS.length && xs != null && ys != null && i < xs.length && i < ys.length; i++) {
                JSONObject p = new JSONObject();
                p.put("x", (double) xs[i]);
                p.put("y", (double) ys[i]);
                pos.put(GROUP_KEYS[i], p);
            }
            controls.put("positions", pos);
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                    .putString(KEY_CONTROLS_JSON, controls.toString()).apply();
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    Toast.makeText(RevActivity.this, "Controles salvos", Toast.LENGTH_SHORT).show();
                    syncStateToWebView();
                }
            });
        } catch (Throwable ignored) {
        }
    }

    private class AndroidBridge {
        @JavascriptInterface
        public void onReady() {
            syncStateToWebView();
        }

        @JavascriptInterface
        public void closeOptions() {
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    if (optionsOpen) {
                        toggleOptionsOverlay();
                    }
                }
            });
        }

        @JavascriptInterface
        public void openLiveEditor() {
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    if (optionsOpen) {
                        optionsOpen = false;
                        if (optionsWebView != null) optionsWebView.setVisibility(View.GONE);
                    }
                    try {
                        nativeSetPaused(false);
                    } catch (Throwable ignored) {
                    }
                    try {
                        nativeSetTouchEdit(true);
                    } catch (Throwable ignored) {
                    }
                }
            });
        }

        @JavascriptInterface
        public void openLiveHudEditor() {
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    if (optionsOpen) {
                        optionsOpen = false;
                        if (optionsWebView != null) optionsWebView.setVisibility(View.GONE);
                    }
                    try {
                        nativeSetPaused(false);
                    } catch (Throwable ignored) {
                    }
                    try {
                        nativeSetHudEdit(true);
                    } catch (Throwable ignored) {
                    }
                }
            });
        }

        @JavascriptInterface
        public void saveSettings(String json) {
            try {
                JSONObject root = new JSONObject(json);
                JSONObject video = root.optJSONObject("video");
                JSONObject hud = root.optJSONObject("hud");
                JSONObject controls = root.optJSONObject("controls");

                int renderer = video != null ? Integer.parseInt(video.optString("renderer", "0")) : 0;
                int scale = video != null ? Integer.parseInt(video.optString("resolution", "0")) : 0;
                int texFilter = video != null ? Integer.parseInt(video.optString("textureFilter", "0")) : 0;
                int msaa = video != null ? Integer.parseInt(video.optString("msaa", "1")) : 1;
                int aniso = video != null ? Integer.parseInt(video.optString("aniso", "4")) : 4;
                int fov = video != null ? video.optInt("fov", 0) : 0;
                boolean gfxFog = video == null || video.optBoolean("gfx_fog", true);
                int gfxMipBias = video != null ? Integer.parseInt(video.optString("gfx_mip_bias", "0")) : 0;
                int gfxBrightness = video != null ? video.optInt("gfx_brightness", 100) : 100;
                boolean gfxVsync = video == null || video.optBoolean("gfx_vsync", true);
                String driver = video != null ? video.optString("driver", "system") : "system";
                SharedPreferences.Editor ed = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit();
                if ("system".equals(driver)) {
                    ed.remove(KEY_DRIVER_NAME);
                } else if (!"custom".equals(driver)) {
                    ed.putString(KEY_DRIVER_NAME, driver);
                }
                if (controls != null) {
                    ed.putString(KEY_CONTROLS_JSON, controls.toString());
                    applyTouchJson(controls);
                }
                ed.apply();

                boolean showFps = hud != null && hud.optBoolean("show_fps", false);
                int pip = hud != null ? Integer.parseInt(hud.optString("pip", "0")) : 0;
                int pipSize = hud != null ? hud.optInt("pip_size", 38) : 38;
                int hudMode = hud != null ? Integer.parseInt(hud.optString("hud", "1")) : 1;
                int mapSize = hud != null ? hud.optInt("map_size", 100) : 100;
                int mapOpacity = hud != null ? hud.optInt("map_opacity", 100) : 100;
                int volume = hud != null ? hud.optInt("volume", 100) : 100;
                int speed = hud != null ? hud.optInt("speed", 100) : 100;
                int aimSpeed = hud != null ? hud.optInt("aim_speed", 100) : 100;
                boolean freeCam = hud == null || hud.optBoolean("free_camera", true);
                boolean invY = hud != null && hud.optBoolean("camera_invert_y", false);
                boolean autoBackup = hud == null || hud.optBoolean("auto_backup", true);

                nativeApplySettings(renderer, scale, texFilter, showFps, pip, pipSize, hudMode,
                        volume, speed, aimSpeed, freeCam, invY, autoBackup, mapSize, mapOpacity, msaa, aniso, fov,
                        gfxFog, gfxMipBias, gfxBrightness, gfxVsync);

                JSONObject cheats = root.optJSONObject("cheats");
                if (cheats != null) {
                    nativeApplyCheats(
                            cheats.optBoolean("inf_ammo", false),
                            cheats.optBoolean("no_reload", false),
                            cheats.optBoolean("inf_health", false),
                            cheats.optBoolean("god_mode", false),
                            cheats.optBoolean("all_weapons", false),
                            cheats.optBoolean("all_keys", false),
                            cheats.optBoolean("inf_herbs", false),
                            cheats.optBoolean("inf_grenades", false),
                            cheats.optBoolean("inf_bp", false),
                            cheats.optBoolean("inf_scanner", false),
                            cheats.optBoolean("inf_oxygen", false),
                            cheats.optBoolean("one_hit_kill", false));
                }
            } catch (Throwable ignored) {
            }
        }

        @JavascriptInterface
        public void resetDriver() {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().remove(KEY_DRIVER_NAME).apply();
        }

        @JavascriptInterface
        public void restoreDefaults() {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().clear().apply();
            nativeApplyTouchConfig(false, 1.0f, 0.78f, null, null);
            nativeApplySettings(0, 0, 0, false, 0, 38, 1, 100, 100, 100, true, false, true, 100, 100, 1, 4, 0,
                    true, 0, 100, true);
            nativeApplyCheats(false, false, false, false, false, false, false, false, false, false, false, false);
        }
    }

    /**
     * Restarts the app in a fresh process (called from native code when the player picks Restart in the menu):
     * an alarm relaunches the launcher activity shortly after this process is killed, so SDL and the game start
     * again from scratch.
     */
    public void restartApp() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Context ctx = getApplicationContext();
                    Intent i = ctx.getPackageManager().getLaunchIntentForPackage(ctx.getPackageName());
                    if (i != null) {
                        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                        PendingIntent pi = PendingIntent.getActivity(ctx, 0x524556, i,
                                PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_IMMUTABLE);
                        AlarmManager am = (AlarmManager) ctx.getSystemService(Context.ALARM_SERVICE);
                        if (am != null) {
                            am.set(AlarmManager.RTC, System.currentTimeMillis() + 300, pi);
                        }
                    }
                } catch (Throwable t) {
                    // fall through: the app closes and the player opens it again
                }
                new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    }
                }, 120);
            }
        });
    }

    /** Closes the app cleanly (called from native code on quit). */
    public void exitApp() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                finishAndRemoveTask();
                new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    }
                }, 150);
            }
        });
    }
}
