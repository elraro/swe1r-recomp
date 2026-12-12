package org.swe1r.port;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.Settings;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.channels.FileChannel;

/**
 * The launcher activity. When the game data is in place it starts the game (RacerActivity)
 * straight away. Otherwise, the first time, it asks for the CD image of the PC game and copies
 * the game out of it (GameImport) into the app's own folder, where the native side looks first
 * (src/Port/port_android.c). The game can still be read from /storage/emulated/0/SWE1R instead,
 * with the storage permission.
 */
public class SetupActivity extends Activity {
    private static final String TAG = "swe1r";
    private static final int PICK_IMAGE = 1;
    private static final int STORAGE_PERMISSION = 2;
    private static final File SHARED_DIR = new File("/storage/emulated/0/SWE1R");

    private TextView status;
    private ProgressBar bar;
    private Button pick;
    private Button useShared;
    private Button cancel;
    private Thread worker;
    private volatile boolean cancelRequested;
    /** An import is running in this process: possibly started by an earlier instance. */
    private static volatile boolean importing;
    private boolean resumed;
    private boolean startWhenResumed;
    private long lastUpdate;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (importing) {
            // An earlier instance is still copying (its thread outlives it): leave its staging
            // folder alone, and say so.
            buildUi();
            setBusy(true);
            cancel.setVisibility(View.GONE);
            status.setText(R.string.setup_still_copying);
            waitForOtherImport();
            return;
        }
        File own = getExternalFilesDir(null);
        if (own != null)
            GameImport.cleanUp(own);
        if (gameReady()) {
            startGame();
            return;
        }
        buildUi();
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        if (startWhenResumed) {
            startGame();
            return;
        }
        // back from the "All files access" settings screen, or an earlier instance's import done
        if (worker == null && !importing && status != null && gameReady())
            startGame();
    }

    @Override
    protected void onPause() {
        super.onPause();
        resumed = false;
    }

    private void waitForOtherImport() {
        status.postDelayed(() -> {
            if (isFinishing())
                return;
            if (importing) {
                waitForOtherImport();
            } else if (gameReady()) {
                if (resumed)
                    startGame();
                else
                    startWhenResumed = true;
            } else {
                setBusy(false);
                status.setText("");
            }
        }, 1000);
    }

    @Override
    public void onBackPressed() {
        if (worker != null) {
            moveTaskToBack(true); // keep copying; finishing would leave the thread without a screen
            return;
        }
        super.onBackPressed();
    }

    private boolean gameReady() {
        if (GameImport.hasGame(getExternalFilesDir(null)))
            return true;
        return hasStorageAccess() && GameImport.hasGame(SHARED_DIR);
    }

    private boolean hasStorageAccess() {
        if (Build.VERSION.SDK_INT >= 30)
            return Environment.isExternalStorageManager();
        if (Build.VERSION.SDK_INT >= 23)
            return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
        return true;
    }

    private void startGame() {
        startActivity(new Intent(this, RacerActivity.class));
        finish();
    }

    // ---- UI ----

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private TextView text(String s, float sp, int color) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setPadding(0, dp(6), 0, dp(6));
        return t;
    }

    private void buildUi() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(32), dp(24), dp(32), dp(24));
        col.setGravity(Gravity.CENTER_HORIZONTAL);

        col.addView(text(getString(R.string.setup_title), 24, Color.WHITE));
        col.addView(text(getString(R.string.setup_body), 16, Color.LTGRAY));

        pick = new Button(this);
        pick.setText(R.string.setup_pick);
        pick.setOnClickListener(v -> pickImage());
        col.addView(pick);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setVisibility(View.GONE);
        col.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT));

        status = text("", 14, Color.LTGRAY);
        col.addView(status);

        cancel = new Button(this);
        cancel.setText(android.R.string.cancel);
        cancel.setVisibility(View.GONE);
        cancel.setOnClickListener(v -> cancelRequested = true);
        col.addView(cancel);

        col.addView(text(getString(R.string.setup_shared, SHARED_DIR.getPath()), 14, Color.GRAY));
        useShared = new Button(this);
        useShared.setText(R.string.setup_use_shared);
        useShared.setOnClickListener(v -> useSharedFolder());
        col.addView(useShared);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.BLACK);
        scroll.addView(col);
        setContentView(scroll);
    }

    private void setBusy(boolean busy) {
        pick.setEnabled(!busy);
        useShared.setEnabled(!busy);
        bar.setVisibility(busy ? View.VISIBLE : View.GONE);
        cancel.setVisibility(busy ? View.VISIBLE : View.GONE);
        if (busy)
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    private void showError(String message) {
        setBusy(false);
        status.setText("");
        new AlertDialog.Builder(this)
                .setTitle(R.string.setup_failed)
                .setMessage(message)
                .setPositiveButton(android.R.string.ok, null)
                .show();
    }

    // ---- the CD image ----

    private void pickImage() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*"); // .iso has no MIME type every file manager agrees on
        try {
            startActivityForResult(i, PICK_IMAGE);
        } catch (Exception e) {
            showError(getString(R.string.setup_no_picker));
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == PICK_IMAGE && resultCode == RESULT_OK && data != null && data.getData() != null)
            importImage(data.getData());
    }

    private void importImage(Uri uri) {
        File dest = getExternalFilesDir(null);
        if (dest == null) {
            showError(getString(R.string.setup_no_storage));
            return;
        }
        final ParcelFileDescriptor pfd;
        final IsoImage iso;
        final IsoImage.Entry gameDir;
        final long total;
        try {
            pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd == null)
                throw new IOException("cannot open the file");
            FileChannel channel = new FileInputStream(pfd.getFileDescriptor()).getChannel();
            try {
                channel.size();
                iso = new IsoImage(channel);
            } catch (IOException e) {
                pfd.close();
                throw e;
            }
            gameDir = GameImport.findGameDir(iso);
            if (gameDir == null) {
                pfd.close();
                showError(getString(R.string.setup_not_racer));
                return;
            }
            total = GameImport.sizeOf(iso, gameDir);
        } catch (Exception e) {
            Log.w(TAG, "cannot read the image", e);
            showError(getString(R.string.setup_bad_image, String.valueOf(e.getMessage())));
            return;
        }
        if (dest.getUsableSpace() < total + 32L * 1024 * 1024) {
            try { pfd.close(); } catch (IOException ignored) {}
            showError(getString(R.string.setup_no_space, total / (1024 * 1024)));
            return;
        }

        cancelRequested = false;
        importing = true;
        setBusy(true);
        status.setText(R.string.setup_copying);
        worker = new Thread(() -> {
            String error = null;
            try {
                GameImport.run(iso, gameDir, dest, new GameImport.Progress() {
                    @Override
                    public void update(long done, long all, String file) {
                        long now = System.currentTimeMillis();
                        if (now - lastUpdate < 100 && done < all)
                            return;
                        lastUpdate = now;
                        int permille = (int) (done * 1000 / Math.max(1, all));
                        String line = getString(R.string.setup_progress, done / (1024 * 1024), all / (1024 * 1024), file);
                        runOnUiThread(() -> {
                            bar.setProgress(permille);
                            status.setText(line);
                        });
                    }

                    @Override
                    public boolean cancelled() {
                        return cancelRequested;
                    }
                });
            } catch (Exception e) {
                Log.w(TAG, "import failed", e);
                GameImport.cleanUp(dest);
                error = cancelRequested ? null : String.valueOf(e.getMessage());
            } finally {
                try { pfd.close(); } catch (IOException ignored) {}
                importing = false;
            }
            final String err = error;
            runOnUiThread(() -> {
                worker = null;
                if (GameImport.hasGame(dest)) {
                    if (resumed)
                        startGame();
                    else
                        startWhenResumed = true; // Android does not let a background app start activities
                } else if (err != null) {
                    showError(getString(R.string.setup_copy_failed, err));
                } else {
                    setBusy(false);
                    status.setText(R.string.setup_cancelled);
                }
            });
        }, "swe1r-import");
        worker.start();
    }

    // ---- /storage/emulated/0/SWE1R ----

    private void useSharedFolder() {
        if (hasStorageAccess()) {
            if (GameImport.hasGame(SHARED_DIR))
                startGame();
            else
                showError(getString(R.string.setup_shared_missing, SHARED_DIR.getPath()));
            return;
        }
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                } catch (Exception e2) {
                    Log.w(TAG, "no settings screen for all files access", e2);
                }
            }
        } else if (Build.VERSION.SDK_INT >= 23) {
            requestPermissions(new String[] {
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE }, STORAGE_PERMISSION);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == STORAGE_PERMISSION && hasStorageAccess())
            useSharedFolder();
    }
}
