package org.recomp3ds.rev;

import android.Manifest;
import android.animation.ObjectAnimator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.animation.AccelerateDecelerateInterpolator;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;

/**
 * Title screen activity displayed on launch before starting the SDL3/native game activity.
 * Handles storage access permission (Android 10 to 17), ensures /REV1 exists on external storage,
 * and verifies that the game data is present before launching the game.
 */
public class TitleActivity extends Activity {
    private static final int REQ_STORAGE = 1001;
    private boolean launched = false;
    private boolean askedPermissionOnLaunch = false;
    private ObjectAnimator pulseAnimator;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }

        setContentView(R.layout.activity_title);
        applyImmersiveFullscreen();

        View root = findViewById(R.id.title_root);
        TextView hintText = findViewById(R.id.txt_title_hint);

        root.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                tryStartGame();
            }
        });

        pulseAnimator = ObjectAnimator.ofFloat(hintText, View.ALPHA, 1.0f, 0.35f);
        pulseAnimator.setDuration(1200);
        pulseAnimator.setRepeatMode(ValueAnimator.REVERSE);
        pulseAnimator.setRepeatCount(ValueAnimator.INFINITE);
        pulseAnimator.setInterpolator(new AccelerateDecelerateInterpolator());
        pulseAnimator.start();

        if (hasStoragePermission()) {
            ensureRev1Folder();
        } else if (!askedPermissionOnLaunch) {
            askedPermissionOnLaunch = true;
            requestStoragePermission();
        }

        AppUpdater.checkAndInstallUpdate(this);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (hasStoragePermission()) {
            ensureRev1Folder();
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_STORAGE && hasStoragePermission()) {
            ensureRev1Folder();
        }
    }

    private void tryStartGame() {
        if (!hasStoragePermission()) {
            Toast.makeText(this,
                    "Permita o acesso ao armazenamento para criar/ler a pasta REV1",
                    Toast.LENGTH_LONG).show();
            requestStoragePermission();
            return;
        }
        ensureRev1Folder();
        if (!hasGameData()) {
            showMissingGameDialog();
            return;
        }
        launchGame();
    }

    private boolean hasStoragePermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
                && checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void requestStoragePermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                intent.setData(Uri.parse("package:" + getPackageName()));
                startActivity(intent);
            } catch (Throwable t) {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                } catch (Throwable ignored) {
                }
            }
        } else {
            requestPermissions(new String[] {
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, REQ_STORAGE);
        }
    }

    private File getRev1Dir() {
        return new File(Environment.getExternalStorageDirectory(), "REV1");
    }

    private void ensureRev1Folder() {
        try {
            File rev1 = getRev1Dir();
            if (!rev1.exists()) {
                rev1.mkdirs();
            }
            File gameDir = new File(rev1, "game");
            if (!gameDir.exists()) {
                gameDir.mkdirs();
            }
            File shaderDir = new File(rev1, "shadercache");
            if (!shaderDir.exists()) {
                shaderDir.mkdirs();
            }
        } catch (Throwable ignored) {
        }
    }

    private static boolean hasGameFilesIn(File dir) {
        return dir != null
                && new File(dir, "exheader.bin").isFile()
                && new File(dir, "code.bin").isFile();
    }

    private boolean hasGameData() {
        File rev1 = getRev1Dir();
        if (hasGameFilesIn(new File(rev1, "game")) || hasGameFilesIn(rev1)) {
            return true;
        }
        File extFiles = getExternalFilesDir(null);
        return extFiles != null && hasGameFilesIn(new File(extFiles, "game"));
    }

    private void showMissingGameDialog() {
        String gamePath = new File(getRev1Dir(), "game").getAbsolutePath();
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("Dados do jogo não encontrados")
                .setMessage("Os arquivos do jogo não foram encontrados.\n\n"
                        + "Copie exheader.bin, code.bin, romfs.bin e a pasta exefs/ para:\n\n"
                        + gamePath)
                .setPositiveButton("Tentar novamente", new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface dialog, int which) {
                        if (hasGameData()) {
                            launchGame();
                        } else {
                            Toast.makeText(TitleActivity.this,
                                    "Dados ainda não encontrados em " + gamePath,
                                    Toast.LENGTH_SHORT).show();
                        }
                    }
                })
                .setNegativeButton("Fechar", null)
                .show();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveFullscreen();
        }
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_BUTTON_START:
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_SPACE:
                tryStartGame();
                return true;
            default:
                return super.onKeyDown(keyCode, event);
        }
    }

    @Override
    protected void onDestroy() {
        if (pulseAnimator != null) {
            pulseAnimator.cancel();
            pulseAnimator = null;
        }
        super.onDestroy();
    }

    private void launchGame() {
        if (launched) {
            return;
        }
        launched = true;
        Intent intent = new Intent(this, RevActivity.class);
        startActivity(intent);
        overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
        finish();
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveFullscreen() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN);
        }
    }
}
