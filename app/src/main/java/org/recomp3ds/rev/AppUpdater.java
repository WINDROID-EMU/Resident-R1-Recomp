package org.recomp3ds.rev;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;
import android.widget.ProgressBar;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;

/**
 * Checks GitHub Releases on app launch, downloads a newer APK automatically if available,
 * and launches the Android package installer for seamless in-place upgrades.
 */
public final class AppUpdater {
    private static final String TAG = "AppUpdater";
    private static final String LATEST_RELEASE_API =
            "https://api.github.com/repos/WINDROID-EMU/Resident-R1-Recomp/releases/latest";

    private AppUpdater() {}

    public static void checkAndInstallUpdate(final Activity activity) {
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    checkInternal(activity);
                } catch (Throwable t) {
                    Log.d(TAG, "Update check skipped: " + t.getMessage());
                }
            }
        }, "AppUpdater").start();
    }

    private static void checkInternal(final Activity activity) throws Exception {
        PackageInfo pkgInfo = activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0);
        String currentVersion = pkgInfo.versionName != null ? pkgInfo.versionName : "0.0.0";

        HttpURLConnection conn = (HttpURLConnection) new URL(LATEST_RELEASE_API).openConnection();
        conn.setRequestMethod("GET");
        conn.setConnectTimeout(8000);
        conn.setReadTimeout(8000);
        conn.setRequestProperty("Accept", "application/vnd.github+json");
        conn.setRequestProperty("User-Agent", "Resident-R1-Recomp-Android");

        if (conn.getResponseCode() != 200) {
            return;
        }

        StringBuilder sb = new StringBuilder();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(conn.getInputStream()))) {
            String line;
            while ((line = reader.readLine()) != null) {
                sb.append(line);
            }
        } finally {
            conn.disconnect();
        }

        JSONObject release = new JSONObject(sb.toString());
        if (release.optBoolean("draft", false)) {
            return;
        }

        final String tagName = release.optString("tag_name", "");
        if (!isNewerVersion(tagName, currentVersion)) {
            return;
        }

        JSONArray assets = release.optJSONArray("assets");
        if (assets == null || assets.length() == 0) {
            return;
        }

        String apkUrl = null;
        for (int i = 0; i < assets.length(); i++) {
            JSONObject asset = assets.optJSONObject(i);
            if (asset == null) continue;
            String name = asset.optString("name", "");
            if (name.endsWith(".apk") && !name.contains("unsigned")) {
                if (name.contains("release")) {
                    apkUrl = asset.optString("browser_download_url", null);
                    break;
                }
                if (apkUrl == null) {
                    apkUrl = asset.optString("browser_download_url", null);
                }
            }
        }

        if (apkUrl == null || apkUrl.isEmpty()) {
            return;
        }

        final String downloadUrl = apkUrl;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (!activity.isFinishing() && !activity.isDestroyed()) {
                    downloadAndInstall(activity, tagName, downloadUrl);
                }
            }
        });
    }

    private static void downloadAndInstall(final Activity activity, final String version, final String downloadUrl) {
        final ProgressBar progressBar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setIndeterminate(false);
        progressBar.setMax(100);

        final TextView statusText = new TextView(activity);
        statusText.setText("Baixando atualização " + version + "...");
        statusText.setPadding(0, 0, 0, 24);

        LinearLayout container = new LinearLayout(activity);
        container.setOrientation(LinearLayout.VERTICAL);
        container.setPadding(64, 48, 64, 48);
        container.addView(statusText);
        container.addView(progressBar);

        final AlertDialog dialog = new AlertDialog.Builder(activity, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("Atualização disponível")
                .setView(container)
                .setCancelable(false)
                .create();
        dialog.show();

        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    File updatesDir = new File(activity.getCacheDir(), "updates");
                    if (!updatesDir.exists()) {
                        updatesDir.mkdirs();
                    }
                    File outFile = new File(updatesDir, "update.apk");

                    HttpURLConnection conn = openWithRedirects(downloadUrl);
                    final int totalBytes = conn.getContentLength();
                    try (InputStream in = conn.getInputStream();
                         FileOutputStream out = new FileOutputStream(outFile)) {
                        byte[] buf = new byte[16384];
                        long downloaded = 0;
                        int n;
                        int lastPct = -1;
                        while ((n = in.read(buf)) > 0) {
                            out.write(buf, 0, n);
                            downloaded += n;
                            if (totalBytes > 0) {
                                final int pct = (int) ((downloaded * 100L) / totalBytes);
                                if (pct != lastPct) {
                                    lastPct = pct;
                                    activity.runOnUiThread(new Runnable() {
                                        @Override
                                        public void run() {
                                            progressBar.setProgress(pct);
                                            statusText.setText("Baixando atualização " + version + "... " + pct + "%");
                                        }
                                    });
                                }
                            }
                        }
                    } finally {
                        conn.disconnect();
                    }

                    activity.runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            if (dialog.isShowing()) {
                                dialog.dismiss();
                            }
                            installDownloadedApk(activity);
                        }
                    });
                } catch (final Throwable t) {
                    Log.e(TAG, "Download failed", t);
                    activity.runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            if (dialog.isShowing()) {
                                dialog.dismiss();
                            }
                            Toast.makeText(activity,
                                    "Falha ao baixar atualização: " + t.getMessage(),
                                    Toast.LENGTH_LONG).show();
                        }
                    });
                }
            }
        }, "AppUpdaterDownload").start();
    }

    private static HttpURLConnection openWithRedirects(String urlStr) throws Exception {
        String current = urlStr;
        for (int i = 0; i < 6; i++) {
            HttpURLConnection conn = (HttpURLConnection) new URL(current).openConnection();
            conn.setInstanceFollowRedirects(false);
            conn.setConnectTimeout(15000);
            conn.setReadTimeout(30000);
            conn.setRequestProperty("User-Agent", "Resident-R1-Recomp-Android");
            int code = conn.getResponseCode();
            if (code == HttpURLConnection.HTTP_MOVED_PERM
                    || code == HttpURLConnection.HTTP_MOVED_TEMP
                    || code == HttpURLConnection.HTTP_SEE_OTHER
                    || code == 307 || code == 308) {
                String loc = conn.getHeaderField("Location");
                conn.disconnect();
                if (loc == null) break;
                current = loc;
                continue;
            }
            if (code != 200) {
                conn.disconnect();
                throw new IllegalStateException("HTTP " + code);
            }
            return conn;
        }
        throw new IllegalStateException("Too many redirects");
    }

    private static void installDownloadedApk(Activity activity) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                && !activity.getPackageManager().canRequestPackageInstalls()) {
            Toast.makeText(activity,
                    "Permita a instalação de atualizações para este app",
                    Toast.LENGTH_LONG).show();
            Intent permIntent = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + activity.getPackageName()));
            activity.startActivity(permIntent);
            return;
        }

        Uri apkUri = ApkFileProvider.getUpdateApkUri(activity);
        Intent install = new Intent(Intent.ACTION_VIEW);
        install.setDataAndType(apkUri, "application/vnd.android.package-archive");
        install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
        activity.startActivity(install);
    }

    static boolean isNewerVersion(String remoteTag, String localVersion) {
        int[] r = parseVersionParts(remoteTag);
        int[] l = parseVersionParts(localVersion);
        int len = Math.max(r.length, l.length);
        for (int i = 0; i < len; i++) {
            int rv = i < r.length ? r[i] : 0;
            int lv = i < l.length ? l[i] : 0;
            if (rv != lv) {
                return rv > lv;
            }
        }
        return false;
    }

    private static int[] parseVersionParts(String version) {
        if (version == null) return new int[0];
        String cleaned = version.trim();
        if (cleaned.startsWith("v") || cleaned.startsWith("V")) {
            cleaned = cleaned.substring(1);
        }
        int dash = cleaned.indexOf('-');
        if (dash >= 0) {
            cleaned = cleaned.substring(0, dash);
        }
        String[] raw = cleaned.split("\\.");
        int[] parts = new int[raw.length];
        for (int i = 0; i < raw.length; i++) {
            try {
                parts[i] = Integer.parseInt(raw[i].replaceAll("[^0-9]", ""));
            } catch (NumberFormatException ignored) {
                parts[i] = 0;
            }
        }
        return parts;
    }
}
